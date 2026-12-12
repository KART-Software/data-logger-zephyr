cmake_minimum_required(VERSION 3.20.0)

# ADS868x の ADC ドライバ (upstream に入るまでの out-of-tree モジュール)
list(APPEND EXTRA_ZEPHYR_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/../../zephyr-modules/ads868x)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(main_app)

# 土台: 起動とコンソール (main.c)、Linux との rpmsg (rpmsg_platform.c)、キープアライブ (keepalive.c)。
# 機能: CAN の中継 (can_gw.c)、ADC (adc.c、CAN のフレームは kart-can の生成物で組む)
target_sources(app PRIVATE
  src/main.c
  src/rpmsg_platform.c
  src/keepalive.c
  src/can_gw.c
  src/adc.c
  ${CMAKE_CURRENT_SOURCE_DIR}/../../kart-can/generated/kart_can.c
)
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../kart-can/generated)
