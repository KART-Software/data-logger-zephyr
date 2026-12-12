/*
 * adc — ADS8688 (8ch 16bit) を kart-can の周期 (KART_CAN_DL_700_CYCLE_TIME_MS) ごとに読み、
 * kart-can の data_logger (0x700: ch0-3 / 0x701: ch4-7、big-endian の生カウント) で
 * CAN バスと Linux (rpmsgcan0) へ送る (main-app の機能)。
 * apps/can-gw の ADC の部分を移したもの。読み方は Zephyr の ADC ドライバ
 * (zephyr-modules/ads868x) で、チャネルの設定 (レンジ) は DT の overlay で決める。
 *
 * ADS8688 は DT の zephyr,user の io-channels で選ぶ。無いボード (8MM) では何もしない。
 * 送り方は can_gw_send_local() に任せる (Linux へは CAN の受信と同じ経路、バスへは
 * ip link up 済みのときだけ、送信完了を待たない)。
 */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/can.h>

#include "adc.h"
#include "can_gw.h"

#if DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)

#include "kart_can.h"	/* kart-can 生成物 (can.yaml 単一ソース)。周期もここから取る */

BUILD_ASSERT(KART_CAN_DL_700_CYCLE_TIME_MS == KART_CAN_DL_701_CYCLE_TIME_MS,
	     "ADC の 2 フレームは同じ周期で送る (kart-can の can.yaml)");

#if defined(CONFIG_SOC_MIMX8ML8)
/* ---- [8MP] ECSPI1 (DEBIX J2) のクロックを M7 自身で立てる ----
 * Zephyr の ccm ドライバは ECSPI のレートを計算するだけで、gate も root も立てない。
 * falcon 経路では U-Boot proper も通らないので M7 が立てる (apps/adc-dt と同じ)。
 * ROOT120 = ECSPI1_CLK_ROOT: EN | MUX=4 (SYS_PLL1 800MHz) | PRE=/1 | POST=/16 → 50MHz。
 * Linux 側は ECSPI1 を使わず (DT に節が無い)、clk_ignore_unused で止めない取り決め。 */
#include <fsl_clock.h>

#define CCM_ECSPI1_CLK_ROOT	0x3038BC00u	/* CCM TARGET_ROOT120 */
#define ECSPI1_CONREG		0x30820008u

static int adc_ecspi1_clocks_enable(void)
{
	*(volatile uint32_t *)CCM_ECSPI1_CLK_ROOT = (1u << 28) | (4u << 24) | (0u << 16) | 15u;
	CLOCK_EnableClock(kCLOCK_Ecspi1);
	CLOCK_EnableClock(kCLOCK_Gpio5);	/* CS (GPIO5_IO09) */
	/* 前任が SPI 転送中に止められていても白紙から: CONREG=0 (ECSPI disable) */
	*(volatile uint32_t *)ECSPI1_CONREG = 0;
	return 0;
}
SYS_INIT(adc_ecspi1_clocks_enable, PRE_KERNEL_1, 0);
#endif /* CONFIG_SOC_MIMX8ML8 */

#define ADC_SPEC_AND_COMMA(node_id, prop, idx) ADC_DT_SPEC_GET_BY_IDX(node_id, idx),

static const struct adc_dt_spec adc_channels[] = {
	DT_FOREACH_PROP_ELEM(DT_PATH(zephyr_user), io_channels, ADC_SPEC_AND_COMMA)
};

BUILD_ASSERT(ARRAY_SIZE(adc_channels) == 8,
	     "kart-can の 0x700/0x701 は 8ch (zephyr,user の io-channels を 8 本並べる)");

/* 読めなかったチャネルの値 (can-gw と同じ) */
#define ADC_READ_FAILED 0xFFFFu

K_THREAD_STACK_DEFINE(thread_adc_stack, 1536);
static struct k_thread thread_adc_data;

static void adc_task(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	uint16_t v[ARRAY_SIZE(adc_channels)];
	uint16_t buf;
	struct adc_sequence seq = {
		.buffer = &buf,
		.buffer_size = sizeof(buf),
	};
	uint32_t cycles = 0;	/* 送った回数 (表示用) */
	uint32_t read_err = 0;
	uint32_t resync = 0;	/* 遅れて起点を取り直した回数 */
	int64_t n = 0;		/* 起点 t0 からの周期の数 */
	int err;

	for (size_t i = 0; i < ARRAY_SIZE(adc_channels); i++) {
		if (!adc_is_ready_dt(&adc_channels[i])) {
			printk("adc: %s not ready — ADC 無しで続ける\n", adc_channels[i].dev->name);
			return;
		}
		err = adc_channel_setup_dt(&adc_channels[i]);
		if (err < 0) {
			printk("adc: ch%u setup rc=%d — ADC 無しで続ける\n",
			       adc_channels[i].channel_id, err);
			return;
		}
	}
	printk("adc: ADS8688 %u ch, every %u ms -> CAN 0x%03x/0x%03x + rpmsgcan0\n",
	       (unsigned int)ARRAY_SIZE(adc_channels), KART_CAN_DL_700_CYCLE_TIME_MS,
	       KART_CAN_DL_700_FRAME_ID, KART_CAN_DL_701_FRAME_ID);

	/* 周期は起点からの絶対時刻で刻む (読みと送りにかかった時間でずれないように)。
	 * 遅れが 1 周期を超えたら起点を今に取り直す (追いつこうとして連発しない) */
	const int64_t period_us = (int64_t)KART_CAN_DL_700_CYCLE_TIME_MS * 1000;
	int64_t t0 = k_ticks_to_us_floor64(k_uptime_ticks());

	while (1) {
		for (size_t i = 0; i < ARRAY_SIZE(adc_channels); i++) {
			(void)adc_sequence_init_dt(&adc_channels[i], &seq);
			if (adc_read_dt(&adc_channels[i], &seq) == 0) {
				v[i] = buf;
			} else {
				v[i] = ADC_READ_FAILED;
				read_err++;
			}
		}

		/* フレームの並びは kart-can (can.yaml) の生成 pack に任せる。値は生カウント */
		const struct kart_can_dl_700_t m700 = {
			.dl_adc_ch0 = v[0], .dl_adc_ch1 = v[1],
			.dl_adc_ch2 = v[2], .dl_adc_ch3 = v[3],
		};
		const struct kart_can_dl_701_t m701 = {
			.dl_adc_ch4 = v[4], .dl_adc_ch5 = v[5],
			.dl_adc_ch6 = v[6], .dl_adc_ch7 = v[7],
		};
		struct can_frame frame = {
			.id = KART_CAN_DL_700_FRAME_ID,
			.dlc = 8,
		};

		kart_can_dl_700_pack(frame.data, &m700, sizeof(frame.data));
		can_gw_send_local(&frame);
		frame.id = KART_CAN_DL_701_FRAME_ID;
		kart_can_dl_701_pack(frame.data, &m701, sizeof(frame.data));
		can_gw_send_local(&frame);

		cycles++;
		if (cycles % (60000u / KART_CAN_DL_700_CYCLE_TIME_MS) == 0) {	/* 約 1 分ごと */
			printk("adc: %u cycles, read errors %u, resync %u\n",
			       cycles, read_err, resync);
		}

		n++;
		int64_t next = t0 + n * period_us;
		int64_t now = k_ticks_to_us_floor64(k_uptime_ticks());

		if (now - next > period_us) {
			t0 = now;
			n = 1;
			next = now + period_us;
			resync++;
		}
		k_sleep(K_TIMEOUT_ABS_TICKS(k_us_to_ticks_ceil64(next)));
	}
}

void adc_start(void)
{
	k_thread_create(&thread_adc_data, thread_adc_stack,
			K_THREAD_STACK_SIZEOF(thread_adc_stack),
			adc_task, NULL, NULL, NULL,
			K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
}

#else /* ADC の無いボード */

void adc_start(void)
{
	printk("adc: このボードの DT に ADC (zephyr,user の io-channels) が無い — 無効\n");
}

#endif /* DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels) */
