/*
 * can_gw — CAN コントローラ ⇄ rpmsg "rpmsg-can" の双方向 CAN ゲートウェイ (main-app の機能)。
 * 仕様は can_gw.c の冒頭。
 */
#ifndef CAN_GW_H_
#define CAN_GW_H_

#include <zephyr/drivers/can.h>

/* CAN コントローラの準備と、中継のスレッドを起こす (rpmsg が使えるようになってから始める) */
void can_gw_start(void);

/* M コアの中で作ったフレーム (ADC など) を、Linux (rpmsgcan0) と CAN バスの両方へ送る。
 * Linux へは CAN の受信と同じキューに積む。バスへは CAN が起動している (ip link up 済み)
 * ときだけ送り、送信の完了は待たない (ACK の相手が居なくても呼び手を止めない)。
 * 返り値: 0、または Linux 向けのキューが満杯で積めなかったとき -ENOMSG */
int can_gw_send_local(const struct can_frame *frame);

#endif /* CAN_GW_H_ */
