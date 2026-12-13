/*
 * adc — ADS8688 (8ch 16bit) を一定周期で読み、kart-can の data_logger (0x700/0x701) で
 * CAN バスと Linux (rpmsgcan0) へ送る (main-app の機能)。
 */
#ifndef ADC_H_
#define ADC_H_

/* DT (zephyr,user の io-channels) に ADC が無いボードでは何もしない */
void adc_start(void);

#endif /* ADC_H_ */
