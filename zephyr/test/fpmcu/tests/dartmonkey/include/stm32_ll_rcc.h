/* Copyright 2024 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef __STM32_LL_RCC_H
#define __STM32_LL_RCC_H

#include <stdint.h>

#define LL_RCC_SYS_CLKSOURCE_HSI 0x00000000U
#define LL_RCC_SYS_CLKSOURCE_PLL1 0x00000003U

#define LL_RCC_SYS_CLKSOURCE_STATUS_HSI 0x00000000U
#define LL_RCC_SYS_CLKSOURCE_STATUS_PLL1 0x00000018U

#define LL_RCC_AHB_DIV_1 0x00000000U
#define LL_RCC_AHB_DIV_2 0x00000008U

#define LL_RCC_APB1_DIV_1 0x00000000U
#define LL_RCC_APB1_DIV_2 0x00000004U

#define LL_RCC_APB2_DIV_1 0x00000000U
#define LL_RCC_APB2_DIV_2 0x00000004U

#define LL_RCC_APB3_DIV_1 0x00000000U
#define LL_RCC_APB3_DIV_2 0x00000004U

#define LL_RCC_APB4_DIV_1 0x00000000U
#define LL_RCC_APB4_DIV_2 0x00000004U

#define LL_RCC_PLLSOURCE_HSI 0U

#define LL_RCC_PLLVCORANGE_WIDE 0x00000000UL
#define LL_RCC_PLLINPUTRANGE_8_16 0x00000003UL

void LL_RCC_PLL1_Enable(void);
uint32_t LL_RCC_PLL1_IsReady(void);
void LL_RCC_PLL1_Disable(void);

void LL_RCC_SetAHBPrescaler(uint32_t Prescaler);
void LL_RCC_SetAPB1Prescaler(uint32_t Prescaler);
void LL_RCC_SetAPB2Prescaler(uint32_t Prescaler);
void LL_RCC_SetAPB3Prescaler(uint32_t Prescaler);
void LL_RCC_SetAPB4Prescaler(uint32_t Prescaler);

void LL_RCC_SetSysClkSource(uint32_t Source);
uint32_t LL_RCC_GetSysClkSource(void);

uint32_t LL_RCC_HSI_IsReady(void);
void LL_RCC_HSI_Enable(void);

void LL_RCC_PLL_SetSource(uint32_t PLLSource);

void LL_RCC_PLL1_SetM(uint32_t M);

void LL_RCC_PLL1_SetVCOInputRange(uint32_t VCOInputRange);
void LL_RCC_PLL1_SetVCOOutputRange(uint32_t VCOOutputRange);

void LL_RCC_PLL1_SetN(uint32_t N);

void LL_RCC_PLL1_SetP(uint32_t P);
void LL_RCC_PLL1P_Enable(void);

void LL_RCC_PLL1Q_Disable(void);
void LL_RCC_PLL1_SetQ(uint32_t P);
void LL_RCC_PLL1R_Disable(void);
void LL_RCC_PLL1_SetR(uint32_t P);

void LL_RCC_PLL2P_Disable(void);
void LL_RCC_PLL2Q_Disable(void);
void LL_RCC_PLL2R_Disable(void);

void LL_RCC_PLL3P_Disable(void);
void LL_RCC_PLL3Q_Disable(void);
void LL_RCC_PLL3R_Disable(void);

#endif /* __STM32_LL_RCC_H */
