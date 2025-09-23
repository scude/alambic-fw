#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN

#define LV_COLOR_DEPTH 16
#define LV_COLOR_16_SWAP 0   /* 0: RGB565, 1: BGR565 selon ton écran */

#define LV_FONT_MONTSERRAT_14 1

/* Mémoire : tu peux ajuster selon la RAM disponible */
#define LV_MEM_SIZE (32U * 1024U)

#endif