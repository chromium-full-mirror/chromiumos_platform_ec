/* Copyright 2020 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_ZEPHYR_CONSOLE_SHIM_H_
#define PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_ZEPHYR_CONSOLE_SHIM_H_

#include <zephyr/shell/shell.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * console_buf_notify_chars() - Notify the console host command buffer
 * of bytes on the console.
 *
 * @s:			The pointer to the string.
 * @len:		The size of the string.
 *
 * Return: the number of bytes consumed.
 */
size_t console_buf_notify_chars(const char *s, size_t len);

/**
 * get_shell_thread() - Get the thread id for the shell backend
 *
 * @returns Backend shell thread id or NULL if not enabled
 */
k_tid_t get_shell_thread(void);

/**
 * zephyr_print() - Write a pre-formatted string to the console outputs
 * (panic log, Zephyr shell TX stream, and AP console buffer).
 *
 * @buff:		Pointer to the string buffer (must be NUL-terminated).
 * @size:		Length of the string in bytes (excluding NUL).
 */
void zephyr_print(const char *buff, size_t size);

/**
 * zephyr_console_panic() - Switch the Zephyr shell transport to blocking
 * mode during a panic so output drains synchronously.
 */
void zephyr_console_panic(void);

#ifdef __cplusplus
}
#endif

#endif /* PLATFORM_EC_ZEPHYR_SHIM_INCLUDE_ZEPHYR_CONSOLE_SHIM_H_ */
