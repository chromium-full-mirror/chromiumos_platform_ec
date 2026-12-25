/* Copyright 2025 The ChromiumOS Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Filename: rtkupdate.c         For Chipset: RTK EC
 *
 * Function: RTK Flash Utility
 */

#include "uart_utils.h"
#include "zephyr/chip/rtk_flame/rtk_flame_protocol.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#define TOOL_VERSION 0.13
#define SUB_VERSION 0.2

#define BAUDRATE B115200
/* UART sync data */
#define UART_SYNC_BYTE 0x5A
#define UART_SYNC_RESPONSE 0xA5
/* The magic number in packet header */
#define MAGIC_NUMBER_0 0x4B
#define MAGIC_NUMBER_1 0x54
#define MAGIC_NUMBER_2 0x52
#define MAGIC_NUMBER_3 0x43
/* Tell EC which SRAM address the UART data should be stored at */
#define SRAM_BASE_ADDRESS 0x20020000
#define SRAM_CMD_BASE_ADDRESS 0x2005F000
#define UPLOAD_HEADER_SRAM_ADDRESS 0x20010000
#define FRAME_SRAM_BASE_ADDRESS 0x20010020
/* Tell EC which function pointer address to execute next */
#define UPLOAD_FUNCTION_POINTER 0x20010020
/* Retry count */
#define SYNC_RETRY_CNT 3
#define FLASH_RETRY_CNT 2
#define ROUND_CRC_RETRY_CNT 5
/*
 * Control ops retry up to 3x; read_bin() retries up to 5x per 4095-byte chunk
 * using set_cmd_sel_once() (avoiding nested retry multiplication), capping a
 * wedged chunk well inside flash_ec's 600s timeout (~31s on a dead link).
 */
#define CTRL_RETRY_CNT 3
#define READ_RETRY_CNT 5
/* Timeout value */
#define RESPONSE_TIMEOUT 5 /* in seconds */
#define FRAME_RESPONSE_TIMEOUT 5 /* in seconds */
#define WP_RESPONSE_TIMEOUT 2 /* in seconds */
#define OPR_TIMEOUT 10L /* in seconds */
#define WAIT_INTERVAL 100 /* in milliseconds */
/* Debug label */
#define TOOL_DBG 0
#define PRINT_RECEIVED_UNEXPECTED_DATA_ERR 1

#define SPI_INCREMENT 0x1000 /* Address increment per round */
#define PACKET_HEADER_LENGTH 6 /* Length of packet header */
#define CHECKSUM_LENGTH 2 /* Length of checksum */
#define DEFAULT_VALUE 0x00 /* Default value in packet */
#define PAGE_SIZE 256 /* 256 bytes per page */
#define PAGES_PER_ROUND 16 /* 16 pages per round */
#define MAX_PACKET_A_SIZE (PACKET_HEADER_LENGTH + PAGE_SIZE + CHECKSUM_LENGTH)
/*
 * Keep Packet A wire frames <= 64 bytes so servod's stm32uart TX loop sends
 * each packet in one 64-byte USB bulk transfer without inserting inter-chunk
 * delays that trigger the RTS5915 bootrom's mid-packet RX timeout.
 */
#define MAX_PACKET_A_DATA_SIZE \
	(64 - PACKET_HEADER_LENGTH - CHECKSUM_LENGTH) /* 56 bytes */
#define RETRY_COUNT_FOR_SEND_PAGES 10

/* Command type opcode */
enum command_type {
	SUCCESS_PROGRAM_TO_FLASH = 0x03,
	SUCCESS_READ_FROM_FLASH = 0x05,
	START_FRAME_TO_WRITE_TO_FLASH = 0x06,
	WRITE_DATA_TO_SRAM = 0x09,
	WP_COMMAND = 0x0C /* Write protect command */
};

#define TTY_CHANGED 1
#define TTY_NO_CHANGE 0

#if TOOL_DBG
#define DBG_PRINT(format, args...) fprintf(stderr, format, ##args)
#else
#define DBG_PRINT(format, args...)
#endif

#if PRINT_RECEIVED_UNEXPECTED_DATA_ERR
#define ERR_PRINT(format, args...) fprintf(stderr, format, ##args)
#else
#define ERR_PRINT(format, args...)
#endif

static struct termios saved_tty;
static uint8_t tty_changed = TTY_NO_CHANGE;
static int g_uart_fd;
static int bootrom_timeouts;
static int ctrl_retries;
static int crc_retries;

/* Function to calculate Tool-side checksum (sum of all bytes) */
uint16_t calculate_checksum_tool(const unsigned char *data, size_t length)
{
	uint16_t checksum_chk = 0;
	for (size_t i = 0; i < length; i++) {
		checksum_chk += data[i]; /* Sum each byte */
	}
	return checksum_chk;
}

/* Restore UART settings if we ever changed them */
void restore_uart(int fd)
{
	if (tty_changed) {
		tcsetattr(fd, TCSANOW, &saved_tty);
		tty_changed = TTY_NO_CHANGE;
	}
}

/* Function: Set up UART */
int configure_uart(int fd)
{
	struct termios tty;
	speed_t baudrate;

	/* store original setting*/
	if (tcgetattr(fd, &saved_tty) != 0) {
		perror("tcgetattr failed");
		return -1;
	}

	tty = saved_tty;
	tty_changed = TTY_CHANGED;

	/* Set baud rate */
	baudrate = BAUDRATE;
	cfsetospeed(&tty, baudrate);
	cfsetispeed(&tty, baudrate);
	tty.c_cflag |= baudrate;
	tty.c_cflag |= CS8;

	/* Enable software flow control (XON/XOFF) for pseudoterminals */
	tty.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR |
			 ICRNL | IXON);

	/* Set raw mode */
	tty.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);

	/* Disable output processing */
	tty.c_oflag &= ~OPOST;

	/*
	 * Set pure read timeout of 0.5 second (VMIN=0, VTIME>0) so read()
	 * cannot block indefinitely if another reader consumes input between
	 * poll() and read().
	 */
	tty.c_cc[VTIME] = 5;
	tty.c_cc[VMIN] = 0;
	tty.c_cflag |= (CLOCAL | CREAD); /* ignore modem controls */

	/* enable reading */
	tty.c_cflag &= ~(PARENB | PARODD); /* shut off parity */
	tcflush(fd, TCIFLUSH);

	/* Apply settings */
	if (tcsetattr(fd, TCSANOW, &tty) != 0) {
		perror("tcsetattr failed");
		tty_changed = TTY_NO_CHANGE;
		return -1;
	}

	return 0;
}

/* Function: Read file wrapper function for specific bytes */
int read_exact(int fd, unsigned char *buf, size_t count, int timeout_ms)
{
	size_t total_read = 0;
	while (total_read < count) {
		struct pollfd fds;
		fds.fd = fd;
		fds.events = POLLIN;
		int ret = poll(&fds, 1, timeout_ms);

		if (ret < 0) {
			DBG_PRINT("poll failed\n");
			return -1;
		}
		if (ret == 0) {
			DBG_PRINT("timed out\n");
			return -1;
		}

		ssize_t bytes_read =
			read(fd, buf + total_read, count - total_read);
		if (bytes_read <= 0) {
			DBG_PRINT("read failed\n");
			return -1;
		}
		total_read += bytes_read;
	}
	return 0;
}

/* Function: UART synchronization */
int uart_sync(int uart_fd)
{
	unsigned char sync_send = UART_SYNC_BYTE;
	unsigned char sync_receive;
	int retry = SYNC_RETRY_CNT;

	printf("UART_SYNC operation initiated\n");

	while (retry--) {
		uart_flush(uart_fd);

		/* Send sync byte */
		if (write(uart_fd, &sync_send, 1) != 1) {
			perror("Failed to send sync byte");
			return 1;
		}
		DBG_PRINT("Sent sync byte: 0x%X\n", sync_send);

		/* Wait for response */
		int ret = read_exact(uart_fd, &sync_receive, 1, 1000);
		if (ret == 0) {
			DBG_PRINT("Received response: 0x%X\n", sync_receive);
			if (sync_receive == UART_SYNC_RESPONSE) {
				printf("UART sync successful\n");
				return 0; /* Sync successful */
			} else {
				/* Note - if you see this debug message, either
				 * the EC failed to enter bootrom mode, or
				 * the uart_flush() operation failed to drain
				 * receive channel.
				 */
				printf("Unexpected response: 0x%X (expected 0xA5)\n",
				       sync_receive);
			}
		} else {
			DBG_PRINT("Failed to read sync response");
		}

		/* Retry if not successful */
		if (retry > 0) {
			DBG_PRINT("Retrying UART sync... (%d attempts left)\n",
				  retry);
			sleep(1); /* Wait 1 second before retrying */
		}
	}

	fprintf(stderr, "UART sync failed after 3 attempts\n");
	return 1; /* Sync failed */
}

/* Function: Build and send upload header packet */
int send_upload_header(int uart_fd, uint32_t sram_address, uint32_t spi_address,
		       uint32_t data_size_to_write)
{
	unsigned char packet[24];

	/* Construct packet (upload header command is fixed at 0x09) */
	packet[0] = WRITE_DATA_TO_SRAM;
	packet[1] = 0x0F;

	/* Header address */
	packet[2] = (sram_address >> 24) & 0xFF;
	packet[3] = (sram_address >> 16) & 0xFF;
	packet[4] = (sram_address >> 8) & 0xFF;
	packet[5] = sram_address & 0xFF;

	/* Magic number is fixed at 0x4B, 0x54, 0x52, 0x43 */
	packet[6] = MAGIC_NUMBER_0;
	packet[7] = MAGIC_NUMBER_1;
	packet[8] = MAGIC_NUMBER_2;
	packet[9] = MAGIC_NUMBER_3;

	/* Data size to write */
	packet[10] = data_size_to_write & 0xFF;
	packet[11] = (data_size_to_write >> 8) & 0xFF;
	packet[12] = (data_size_to_write >> 16) & 0xFF;
	packet[13] = (data_size_to_write >> 24) & 0xFF;

	/* Content address: 0x20020000 */
	packet[14] = 0x00;
	packet[15] = 0x00;
	packet[16] = 0x02;
	packet[17] = 0x20;

	/* SPI address */
	packet[18] = spi_address & 0xFF;
	packet[19] = (spi_address >> 8) & 0xFF;
	packet[20] = (spi_address >> 16) & 0xFF;
	packet[21] = (spi_address >> 24) & 0xFF;

	/* Calculate checksum */
	uint16_t checksum = calculate_checksum_tool(packet, 22);

	/* Add checksum */
	packet[22] = (checksum >> 8) & 0xFF;
	packet[23] = checksum & 0xFF;

	/* Send packet */
	ssize_t bytes_written = write(uart_fd, packet, 24);
	if (bytes_written != 24) {
		perror("Failed to send upload header packet");
		return -1;
	}

	DBG_PRINT(
		"Sent Upload Header: SRAM Address=0x%08x, SPI Address=0x%08x, "
		"Data Size to Write = 0x %08x, "
		"checksum = 0x %04x\n ",
		sram_address, spi_address, data_size_to_write, checksum);

	return 0;
}

/* Function: Build and send Packet A (data packet) */
int send_packet_a(int uart_fd, uint8_t command, size_t data_size,
		  uint32_t sram_address, const unsigned char *data)
{
	size_t packet_length =
		PACKET_HEADER_LENGTH + data_size + CHECKSUM_LENGTH;
	unsigned char packet[MAX_PACKET_A_SIZE];

	/* Build packet */
	packet[0] = command;
	packet[1] = (data_size - 1); /* Original data size (off-by-one data)*/
	packet[2] = (sram_address >> 24) & 0xFF;
	packet[3] = (sram_address >> 16) & 0xFF;
	packet[4] = (sram_address >> 8) & 0xFF;
	packet[5] = sram_address & 0xFF;

	/* Copy data into the packet */
	memcpy(&packet[PACKET_HEADER_LENGTH], data, data_size);

	/* Calculate checksum (simple summation) */
	uint16_t checksum = calculate_checksum_tool(
		packet, PACKET_HEADER_LENGTH + data_size);

	/* Add checksum to the end of the packet */
	packet[PACKET_HEADER_LENGTH + data_size] = (checksum >> 8) &
						   0xFF; /* High
							    byte
							  */
	packet[PACKET_HEADER_LENGTH + data_size + 1] = checksum & 0xFF; /* Low
									   byte
									 */

	/* Send the packet */
	ssize_t bytes_written = write(uart_fd, packet, packet_length);
	if (bytes_written != packet_length) {
		perror("Failed to send Packet A");
		return -1;
	}

	DBG_PRINT("Sent Packet A: Command=0x%X, Data Size=%zu, "
		  "SRAM Address = 0x %08X, "
		  "checksum = 0x %04X\n ",
		  command, data_size, sram_address, checksum);

	return 0;
}

/* Function: Build and send Packet B */
int send_packet_b(int uart_fd, uint8_t command, uint32_t func_pointer)
{
	size_t packet_length = PACKET_HEADER_LENGTH + CHECKSUM_LENGTH;
	unsigned char packet[8];

	packet[0] = command;
	packet[1] = DEFAULT_VALUE; /* Fixed default value */
	packet[2] = (func_pointer >> 24) & 0xFF;
	packet[3] = (func_pointer >> 16) & 0xFF;
	packet[4] = (func_pointer >> 8) & 0xFF;
	packet[5] = func_pointer & 0xFF;

	/* Calculate checksum */
	uint16_t checksum =
		calculate_checksum_tool(packet, PACKET_HEADER_LENGTH);
	packet[PACKET_HEADER_LENGTH] = (checksum >> 8) & 0xFF;
	packet[PACKET_HEADER_LENGTH + 1] = checksum & 0xFF;

	/* Send the packet */
	ssize_t bytes_written = write(uart_fd, packet, packet_length);
	if (bytes_written != packet_length) {
		perror("Failed to send Packet B");
		return -1;
	}

	DBG_PRINT(
		"Sent Packet B: Command=0x%X, Function Pointer=0x%08X, checksum=0x%04X\n",
		command, func_pointer, checksum);

	return 0;
}

/* Function: Wait for EC response with timeout */
int wait_for_response(int uart_fd, uint8_t expected_response,
		      int timeout_seconds)
{
	unsigned char response;
	int ret;

	DBG_PRINT("starting read\n");
	ret = read_exact(uart_fd, &response, 1, timeout_seconds * 1000);
	DBG_PRINT("finish read\n");
	if (ret == 0) {
		if (response == expected_response) {
			DBG_PRINT("Received response: 0x%X\n", response);
			return 0; /* Success */
		} else if (response == 0xFF) {
			/* b/359582898#comment55 - the Realtek bootrom
			 * can timeout if the host is slow to fill the
			 * the receiver FIFO.  The backed can be safely retried
			 * so only log how many times this happens to keep
			 * the console output cleaner.
			 */
			bootrom_timeouts++;
		} else {
			ERR_PRINT(
				"\nUnexpected response: 0x%X (expected: 0x%X)\n",
				response, expected_response);
		}
		return -1;
	}

	fprintf(stderr, "waiting for response fail, need data: 0x%X\n",
		expected_response);

	return -1;
}

/* Function: Send upload header and wait for ACK with retries */
static int send_upload_header_ack(int uart_fd, uint32_t sram_address,
				  uint32_t spi_address, uint32_t data_size)
{
	for (int attempt = 0; attempt <= CTRL_RETRY_CNT; attempt++) {
		if (attempt > 0) {
			ctrl_retries++;
			usleep(200 * 1000);
		}
		uart_flush(uart_fd);
		if (send_upload_header(uart_fd, sram_address, spi_address,
				       data_size) != 0) {
			return -1;
		}
		if (wait_for_response(uart_fd, WRITE_DATA_TO_SRAM,
				      RESPONSE_TIMEOUT) == 0) {
			return 0;
		}
	}
	return -1;
}

/*
 * Send a single CMD_SEL update and wait for ACK.
 * Returns 0 on ACK, 1 on transient response timeout/mismatch, -1 on write
 * error.
 */
static int set_cmd_words_once(int uart_fd, const uint32_t *words, size_t count)
{
	uint8_t data_buffer[8];

	if (count == 0 || count > 2) {
		return -1;
	}

	for (size_t i = 0; i < count; i++) {
		rtk_flame_put_le32(&data_buffer[i * 4], words[i]);
	}

	uart_flush(uart_fd);
	if (send_packet_a(uart_fd, WRITE_DATA_TO_SRAM, count * 4,
			  SRAM_CMD_BASE_ADDRESS, data_buffer) != 0) {
		return -1;
	}
	if (wait_for_response(uart_fd, WRITE_DATA_TO_SRAM, RESPONSE_TIMEOUT) !=
	    0) {
		return 1;
	}
	return 0;
}

static int set_cmd_words(int uart_fd, const uint32_t *words, size_t count)
{
	for (int attempt = 0; attempt <= CTRL_RETRY_CNT; attempt++) {
		if (attempt > 0) {
			ctrl_retries++;
			usleep(200 * 1000);
		}
		int rc = set_cmd_words_once(uart_fd, words, count);
		if (rc <= 0) {
			return rc;
		}
	}
	return -1;
}

static int set_cmd_sel_once(int uart_fd, uint32_t val)
{
	return set_cmd_words_once(uart_fd, &val, 1);
}

/* Function: Set command selection address value (with retries) */
int set_cmd_sel(int uart_fd, uint32_t val)
{
	return set_cmd_words(uart_fd, &val, 1);
}

static int set_cmd_sel_crc(int uart_fd, uint32_t cmd, uint32_t crc)
{
	uint32_t words[2] = { cmd, crc };
	return set_cmd_words(uart_fd, words, 2);
}

static int resync_uart(int uart_fd)
{
	usleep(100 * 1000);
	uart_flush(uart_fd);
	return uart_sync(uart_fd);
}

/*
 * Invoke UPLOAD_FUNCTION_POINTER and read the 2-byte completion status.
 * Returns 0 on status read, 1 on ACK timeout, 2 on status timeout, -1 on write
 * error.
 */
static int exec_monitor(int uart_fd, unsigned char response[2])
{
	uart_flush(uart_fd);
	if (send_packet_b(uart_fd, START_FRAME_TO_WRITE_TO_FLASH,
			  UPLOAD_FUNCTION_POINTER) != 0) {
		return -1;
	}
	if (wait_for_response(uart_fd, START_FRAME_TO_WRITE_TO_FLASH,
			      RESPONSE_TIMEOUT) != 0) {
		return 1;
	}
	if (read_exact(uart_fd, response, 2, 1000) != 0) {
		return 2;
	}
	return 0;
}

/*
 * Confirm CMD_SEL is armed to CRC-32 mode before round 0 using a zero-byte
 * header (no-op for legacy erase/write/read paths). Once armed, the monitor
 * rejects size=0 with 0x06 0x51 instead of returning 0x06 0x03/0x05 or
 * replaying probe metadata.
 */
static int arm_crc32_mode(int uart_fd)
{
	for (int attempt = 0; attempt <= ROUND_CRC_RETRY_CNT; attempt++) {
		if (attempt > 0) {
			crc_retries++;
			fprintf(stderr, "\nCRC-32 arm retry (%d/%d)\n", attempt,
				ROUND_CRC_RETRY_CNT);
			if (resync_uart(uart_fd) != 0) {
				return -1;
			}
		}
		if (send_upload_header_ack(uart_fd, UPLOAD_HEADER_SRAM_ADDRESS,
					   0, 0) != 0 ||
		    set_cmd_sel_crc(uart_fd, RTS_CMD_WRITE_CRC32, 0) != 0) {
			return -1;
		}
		unsigned char response[2];
		int rc = exec_monitor(uart_fd, response);
		if (rc < 0) {
			return -1;
		}
		if (rc == 0 && response[0] == START_FRAME_TO_WRITE_TO_FLASH &&
		    response[1] == WRITE_TO_FLASH_CRC_STATUS) {
			return 0;
		}
	}
	fprintf(stderr, "\nFailed to arm CRC-32 mode after %d retries\n",
		ROUND_CRC_RETRY_CNT);
	return -1;
}

int send_page_from_buf(int uart_fd, const unsigned char *data_buffer,
		       size_t bytes_to_send, uint32_t sram_address,
		       size_t *total_bytes_sent, size_t *page)
{
	if (bytes_to_send == 0) {
		return 0;
	}

	for (size_t offset = 0; offset < bytes_to_send;) {
		size_t chunk_size = bytes_to_send - offset >
						    MAX_PACKET_A_DATA_SIZE ?
					    MAX_PACKET_A_DATA_SIZE :
					    bytes_to_send - offset;
		int retry_count = 0;

		while (1) {
			retry_count++;
			uart_flush(uart_fd);

			DBG_PRINT("Page %zu (+%zu, %zuB), try %d time.\n",
				  *page + 1, offset, chunk_size, retry_count);

			if (send_packet_a(uart_fd, WRITE_DATA_TO_SRAM,
					  chunk_size, sram_address + offset,
					  &data_buffer[offset]) != 0) {
				return -1;
			}

			/* Wait for EC to respond with 0x09 (ACK) */
			if (wait_for_response(uart_fd, WRITE_DATA_TO_SRAM,
					      RESPONSE_TIMEOUT) == 0) {
				break;
			}

			if (retry_count > RETRY_COUNT_FOR_SEND_PAGES) {
				ERR_PRINT(
					"Failed to receive expected response for data page %zu (+%zu)\n",
					*page + 1, offset);
				return -1;
			}

			sleep(1);
		}
		offset += chunk_size;
	}

	*total_bytes_sent += bytes_to_send;
	DBG_PRINT("Page %zu sent successfully. Total bytes sent: %zu\n",
		  *page + 1, *total_bytes_sent);
	(*page)++;

	return 0;
}

/* Function: Send a block of pages */
int send_pages(int uart_fd, FILE *file, uint32_t sram_address,
	       size_t *total_bytes_sent, size_t *page)
{
	unsigned char data_buffer[PAGE_SIZE];
	size_t bytes_read = fread(data_buffer, 1, PAGE_SIZE, file);

	if (bytes_read == 0) {
		if (feof(file)) {
			return 0; /* End of file */
		}
		perror("Failed to read from file");
		return -1;
	}

	return send_page_from_buf(uart_fd, data_buffer, bytes_read,
				  sram_address, total_bytes_sent, page);
}

bool probe_monitor(int uart_fd, char *version_str, size_t version_len,
		   uint32_t *features)
{
	DBG_PRINT("Probing monitor capabilities...\n");

	/* Overload the WRITE_TO_FLASH command to probe whether the currently
	 * running monitor code supports the metadata structure.
	 * Set the SPI address to the magic value RTS_CMD_PROBE_CAP_OFFSET
	 * and set the size to write to 0.
	 * Legacy monitors skip the erase and write operation if the size
	 * is zero, but still return the response bytes 0x06 0x03.
	 */
	if (send_upload_header_ack(uart_fd, UPLOAD_HEADER_SRAM_ADDRESS,
				   RTS_CMD_PROBE_CAP_OFFSET,
				   RTS_CMD_PROBE_CAP_SIZE) != 0) {
		ERR_PRINT(
			"\nFailed to receive expected response for probe upload header\n");
		return false;
	}

	if (send_packet_b(uart_fd, START_FRAME_TO_WRITE_TO_FLASH,
			  UPLOAD_FUNCTION_POINTER) != 0) {
		return false;
	}

	if (wait_for_response(uart_fd, 0x06, RESPONSE_TIMEOUT) != 0) {
		ERR_PRINT(
			"\nFailed to receive expected response (first 0x06 for probe)\n");
		return false;
	}

	/* Read first 2 bytes to distinguish between legacy and new monitor */
	unsigned char header[2];
	if (read_exact(uart_fd, header, 2, 1000) != 0) {
		ERR_PRINT("Failed to read probe response header\n");
		return false;
	}

	if (header[0] == 0x06 && header[1] == 0x03) {
		DBG_PRINT("Legacy monitor detected (no metadata)\n");
		if (version_str) {
			strncpy(version_str, "legacy", version_len - 1);
			version_str[version_len - 1] = '\0';
		}
		if (features) {
			*features = 0;
		}
		return true;
	}

	/* Assume it is metadata, read the remaining 38 bytes */
	unsigned char meta_rest[38];
	if (read_exact(uart_fd, meta_rest, 38, 1000) != 0) {
		ERR_PRINT("Failed to read remaining monitor metadata\n");
		return false;
	}

	uint32_t magic;
	unsigned char *m = (unsigned char *)&magic;
	m[0] = header[0];
	m[1] = header[1];
	m[2] = meta_rest[0];
	m[3] = meta_rest[1];

	if (magic != RTK_FLAME_METADATA_MAGIC) {
		ERR_PRINT("Invalid monitor magic: 0x%08X\n", magic);
		return false;
	}

	if (version_str) {
		strncpy(version_str, (char *)&meta_rest[2], version_len - 1);
		version_str[version_len - 1] = '\0';
	}
	if (features) {
		*features = *(uint32_t *)&meta_rest[34];
	}

	unsigned char response[2];
	int ret = read_exact(uart_fd, response, 2, 1000);
	if (ret != 0) {
		ERR_PRINT("Failed to read final probe response\n");
		return false;
	}

	if ((response[0] != START_FRAME_TO_WRITE_TO_FLASH) ||
	    (response[1] != SUCCESS_PROGRAM_TO_FLASH)) {
		ERR_PRINT("Expected 0x06 0x03 response, received: 0x%X 0x%X\n",
			  response[0], response[1]);
		return false;
	}

	return true;
}

bool get_monitor_metadata(const char *monitor_file, char *version_str,
			  size_t version_len, uint32_t *features)
{
	FILE *f = fopen(monitor_file, "rb");
	if (!f) {
		perror("Unable to open monitor file");
		return false;
	}

	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);

	if (size <= 0 || size > 65536) {
		fclose(f);
		return false;
	}

	unsigned char *buf = (unsigned char *)malloc(size);
	if (!buf) {
		fclose(f);
		return false;
	}

	if (fread(buf, 1, size, f) != size) {
		free(buf);
		fclose(f);
		return false;
	}
	fclose(f);

	bool found = false;
	for (long i = 0; i <= size - 40; i += 4) {
		uint32_t *p = (uint32_t *)&buf[i];
		if (*p == RTK_FLAME_METADATA_MAGIC) {
			if (version_str) {
				strncpy(version_str, (char *)&buf[i + 4],
					version_len - 1);
				version_str[version_len - 1] = '\0';
			}
			if (features)
				*features = *(uint32_t *)&buf[i + 36];
			found = true;
			break;
		}
	}
	free(buf);
	return found;
}

/* Function: Flash process to send data using Packet A */
enum round_result {
	ROUND_OK,
	ROUND_RETRY_CRC,
	ROUND_RETRY_LEGACY_OK,
	ROUND_ERR,
};

static int upload_round(int uart_fd, uint32_t spi_addr,
			const unsigned char *buf, size_t data_size,
			size_t total_sent, size_t page, bool erase_only,
			bool use_crc32)
{
	DBG_PRINT("Sending upload header for new round\n");
	if (send_upload_header_ack(uart_fd, UPLOAD_HEADER_SRAM_ADDRESS,
				   spi_addr, data_size) != 0) {
		fprintf(stderr,
			"\nFailed to receive expected response for upload header\n");
		return -1;
	}

	if (erase_only) {
		DBG_PRINT("Block all 0xFF, sending erase only command\n");
	} else {
		for (size_t i = 0, sent = 0;
		     i < PAGES_PER_ROUND && sent < data_size; i++) {
			size_t page_bytes = data_size - sent > PAGE_SIZE ?
						    PAGE_SIZE :
						    data_size - sent;
			if (send_page_from_buf(uart_fd, &buf[sent], page_bytes,
					       SRAM_BASE_ADDRESS +
						       (i * PAGE_SIZE),
					       &total_sent, &page) != 0) {
				return -1;
			}
			sent += page_bytes;
		}
	}

	if (use_crc32) {
		uint32_t cmd = erase_only ? RTS_CMD_ERASE_ONLY_CRC32 :
					    RTS_CMD_WRITE_CRC32;
		uint32_t crc = compute_round_crc32(cmd, spi_addr,
						   (uint32_t)data_size,
						   erase_only ? NULL : buf);
		return set_cmd_sel_crc(uart_fd, cmd, crc);
	}
	return set_cmd_sel(uart_fd, erase_only ? RTS_CMD_ERASE_ONLY : 0);
}

static enum round_result execute_flash_round(int uart_fd, uint32_t spi_addr,
					     size_t round_idx, bool use_crc32)
{
	unsigned char expected_ok = use_crc32 ? (SUCCESS_PROGRAM_TO_FLASH |
						 WRITE_TO_FLASH_CRC_VERIFIED) :
						SUCCESS_PROGRAM_TO_FLASH;

	for (int attempt = 0; attempt <= FLASH_RETRY_CNT; attempt++) {
		if (attempt > 0) {
			usleep(100 * 1000);
		}
		DBG_PRINT(
			"Round %zu complete, sending function pointer to EC.\n",
			round_idx);
		unsigned char response[2];
		int rc = exec_monitor(uart_fd, response);
		if (rc < 0) {
			return ROUND_ERR;
		}
		if (rc == 1) {
			ERR_PRINT(
				"\nFailed to receive expected response (first 0x06)\n");
			if (attempt == FLASH_RETRY_CNT) {
				printf("\nFailed to retry request EC to execute frame.\n");
			}
			continue;
		}
		if (rc == 2) {
			ERR_PRINT(
				"\nexpected 0x06 0x%02X response, received: no data\n",
				expected_ok);
			continue;
		}
		if (response[0] == START_FRAME_TO_WRITE_TO_FLASH) {
			if (response[1] == expected_ok) {
				return ROUND_OK;
			}
			if (use_crc32 &&
			    response[1] == WRITE_TO_FLASH_CRC_STATUS) {
				return ROUND_RETRY_CRC;
			}
			if (use_crc32 &&
			    response[1] == SUCCESS_PROGRAM_TO_FLASH) {
				return ROUND_RETRY_LEGACY_OK;
			}
		}
		ERR_PRINT(
			"\nOffset 0x%0x: expected 0x06 0x%02X response, received: 0x%X 0x%X\n",
			spi_addr, expected_ok, response[0], response[1]);
		if (attempt == FLASH_RETRY_CNT) {
			fprintf(stderr,
				"\n Failed to retry receive frame result.\n");
		}
	}
	return ROUND_ERR;
}

static int flash_round(int uart_fd, uint32_t spi_addr, const unsigned char *buf,
		       size_t data_size, size_t total_sent, size_t page,
		       bool erase_only, bool use_crc32)
{
	int max_retries = use_crc32 ? ROUND_CRC_RETRY_CNT : 0;

	for (int attempt = 0;; attempt++) {
		if (upload_round(uart_fd, spi_addr, buf, data_size, total_sent,
				 page, erase_only, use_crc32) != 0) {
			return -1;
		}
		enum round_result rc = execute_flash_round(
			uart_fd, spi_addr, page / PAGES_PER_ROUND, use_crc32);
		if (rc == ROUND_OK) {
			return 0;
		}
		if (rc == ROUND_ERR) {
			return -1;
		}
		const char *reason = (rc == ROUND_RETRY_LEGACY_OK) ?
					     "unexpected legacy 0x03 response" :
					     "SRAM CRC mismatch";
		if (attempt >= max_retries) {
			fprintf(stderr, "\nOffset 0x%X: %s after %d retries\n",
				spi_addr, reason, max_retries);
			return -1;
		}
		crc_retries++;
		fprintf(stderr,
			"\nOffset 0x%X: %s (attempt %d/%d), re-uploading round\n",
			spi_addr, reason, attempt + 1, max_retries);
		if (resync_uart(uart_fd) != 0) {
			return -1;
		}
		if (rc == ROUND_RETRY_LEGACY_OK &&
		    arm_crc32_mode(uart_fd) != 0) {
			return -1;
		}
	}
}

int flash(int uart_fd, uint32_t spi_start, const char *file_name)
{
	FILE *file = fopen(file_name, "rb");
	int chunks, total_chunks;
	int progress_percent, prev_percent;

	if (!file) {
		perror("Failed to open binary file");
		return -1;
	}

	printf("Flash operation initiated\n");
	ctrl_retries = 0;
	crc_retries = 0;
	char monitor_version[32] = "";
	uint32_t monitor_features = 0;
	bool monitor_supports_erase_only = false;
	bool monitor_supports_crc32 = false;

	if (!probe_monitor(uart_fd, monitor_version, sizeof(monitor_version),
			   &monitor_features)) {
		fprintf(stderr, "Monitor liveness probe failed.\n");
		fclose(file);
		return -1;
	}

	printf("Monitor version: %s\n", monitor_version);
	printf("Monitor features: 0x%08X\n", monitor_features);

	monitor_supports_erase_only =
		(monitor_features & RTK_FLAME_FEATURE_ERASE_ONLY) != 0;
	if (monitor_supports_erase_only) {
		printf("Erase-only mode for blank sectors enabled\n");
	} else {
		printf("Erase-only mode for blank sectors disabled (legacy monitor)\n");
	}

	monitor_supports_crc32 = (monitor_features & RTK_FLAME_FEATURE_CRC32) !=
				 0;
	if (monitor_supports_crc32) {
		if (arm_crc32_mode(uart_fd) != 0) {
			fclose(file);
			return -1;
		}
		printf("Per-round CRC-32 verification enabled\n");
	} else {
		printf("Per-round CRC-32 verification disabled (legacy monitor)\n");
	}

	size_t total_bytes_sent = 0;
	size_t page = 0;
	uint32_t upload_header_spi_address = spi_start;

	/* Get the total file size */
	fseek(file, 0, SEEK_END);
	size_t total_file_size = ftell(file);
	fseek(file, 0, SEEK_SET);
	DBG_PRINT("Total File Size: %zu bytes\n", total_file_size);

	chunks = 0;
	total_chunks = total_file_size / (PAGES_PER_ROUND * PAGE_SIZE);
	if (total_file_size % (PAGES_PER_ROUND * PAGE_SIZE)) {
		total_chunks++;
	}

	prev_percent = -1;
	progress_percent = 0;

	while (total_bytes_sent < total_file_size) {
		progress_percent = (++chunks * 100) / total_chunks;
		if (progress_percent != prev_percent) {
			printf("\rFlashing: %3d%%", progress_percent);
			fflush(stdout);
			prev_percent = progress_percent;
		}

		size_t remaining_data = total_file_size - total_bytes_sent;
		size_t data_size_to_write =
			remaining_data > PAGES_PER_ROUND * PAGE_SIZE ?
				PAGES_PER_ROUND * PAGE_SIZE :
				remaining_data;

		uint8_t round_buffer[PAGES_PER_ROUND * PAGE_SIZE];
		size_t bytes_read =
			fread(round_buffer, 1, data_size_to_write, file);
		if (bytes_read != data_size_to_write) {
			perror("Failed to read from file");
			goto flash_err;
		}

		bool all_ff = true;
		for (size_t j = 0; j < bytes_read; j++) {
			if (round_buffer[j] != 0xFF) {
				all_ff = false;
				break;
			}
		}

		bool use_erase_only = all_ff && monitor_supports_erase_only;
		if (flash_round(uart_fd, upload_header_spi_address,
				round_buffer, bytes_read, total_bytes_sent,
				page, use_erase_only,
				monitor_supports_crc32) != 0) {
			goto flash_err;
		}
		total_bytes_sent += bytes_read;
		page += (bytes_read + PAGE_SIZE - 1) / PAGE_SIZE;
		/* Update SPI address for next round */
		upload_header_spi_address += SPI_INCREMENT;
		DBG_PRINT("EC successfully processed function pointer.\n");
		/* End loop if this is the final round */
		if (total_bytes_sent >= total_file_size) {
			break;
		}
	}

	if (monitor_supports_crc32 || monitor_supports_erase_only) {
		set_cmd_sel(uart_fd, 0x00000000);
	}
	printf("\nFlash operation finished.\n");
	printf("Retries: bootrom_timeouts=%d, ctrl=%d, crc=%d\n",
	       bootrom_timeouts, ctrl_retries, crc_retries);
	fclose(file);
	return 0;

flash_err:
	fclose(file);
	return -1;
}

/* Function: Upload data to SRAM page by page */
int upload_to_sram(int uart_fd, const char *file_name, uint32_t sram_start)
{
	FILE *file = fopen(file_name, "rb");
	if (!file) {
		perror("Failed to open binary file");
		return -1;
	}
	size_t total_bytes_sent = 0;
	size_t page = 0;
	/* Get the total file size */
	fseek(file, 0, SEEK_END);
	size_t total_file_size = ftell(file);
	fseek(file, 0, SEEK_SET);

	DBG_PRINT("Total File Size: %zu bytes\n", total_file_size);

	while (total_bytes_sent < total_file_size) {
		for (size_t i = 0; total_bytes_sent < total_file_size; i++) {
			uint32_t sram_address = sram_start + (i * PAGE_SIZE);

			/* Just send pages to EC's ram */
			if (send_pages(uart_fd, file, sram_address,
				       &total_bytes_sent, &page) != 0) {
				fclose(file);
				return -1;
			}
		}

		/* End loop if this is the final round */
		if (total_bytes_sent >= total_file_size) {
			break;
		}
	}
	fclose(file);
	return 0;
}

/* Function: Frame operation */
int frame(int uart_fd, const char *file_name)
{
	printf("Frame operation initiated\n");
	char monitor_version[32] = "";
	uint32_t monitor_features = 0;

	if (get_monitor_metadata(file_name, monitor_version,
				 sizeof(monitor_version), &monitor_features)) {
		printf("Monitor version: %s\n", monitor_version);
		printf("Monitor features: 0x%08X\n", monitor_features);
	} else {
		fprintf(stderr, "Failed to parse monitor metadata from %s\n",
			file_name);
	}

	if (upload_to_sram(uart_fd, file_name, FRAME_SRAM_BASE_ADDRESS) != 0) {
		return -1;
	}

	printf("Frame operation finished.\n");
	return 0;
}

int load_sram(int uart_fd, const char *file_name)
{
	/* b/518863832: The bootrom hard codes the GOTO target
	 * address to 0x20010020. So this assumes the file
	 * passed to the load_sram method is configured with
	 * the start address and entry point both at this address.
	 */
	uint32_t sram_start = UPLOAD_FUNCTION_POINTER;
	uint32_t sram_entry = UPLOAD_FUNCTION_POINTER;

	printf("Load SRAM operation initiated\n");

	if (upload_to_sram(uart_fd, file_name, sram_start) != 0) {
		return -1;
	}

	DBG_PRINT("Sending entry point to EC: 0x%08X\n", sram_entry);
	if (send_packet_b(uart_fd, START_FRAME_TO_WRITE_TO_FLASH, sram_entry) !=
	    0) {
		return -1;
	}

	if (wait_for_response(uart_fd, 0x06, RESPONSE_TIMEOUT) != 0) {
		ERR_PRINT(
			"\nFailed to receive expected response for entry point execution\n");
		return -1;
	}

	printf("Load SRAM operation finished.\n");
	return 0;
}

/* Function: Write protect (WP) operation */
int write_protect(int uart_fd, uint32_t protect)
{
	printf("Write Protect (WP) operation initiated\n");
	unsigned char packet[2];
	packet[0] = WP_COMMAND;
	/* Only using the lower byte of spi_start */
	packet[1] = protect & 0x000000FF;

	DBG_PRINT("write_protect step 1\n");

	uart_flush(uart_fd);

	DBG_PRINT("write_protect step 2\n");

	/* Send WP command */
	if (write(uart_fd, packet, 2) != 2) {
		perror("Failed to send WP command");
		return -1;
	}

	DBG_PRINT("write_protect step 3\n");
	/* Wait for expected response from EC */
	if (wait_for_response(uart_fd, WP_COMMAND, WP_RESPONSE_TIMEOUT) != 0) {
		fprintf(stderr,
			"Failed to receive expected response for WP operation\n");
		return -1;
	}
	printf("WP operation successful\n");

	return 0;
}

void out_of_read_bin(int uart_fd)
{
	uint32_t sram_address = SRAM_CMD_BASE_ADDRESS;
	uint8_t data_buffer[4];
	data_buffer[0] = 0x00;
	data_buffer[1] = 0x00;
	data_buffer[2] = 0x00;
	data_buffer[3] = 0x00;

	send_packet_a(uart_fd, WRITE_DATA_TO_SRAM, 4, sram_address,
		      data_buffer);
}

/*
 * Read one chunk (up to 4095 bytes) with retries. Uses set_cmd_sel_once() to
 * avoid nested retry multiplication. Returns 0 after both read_exact() and the
 * trailing 0x06 0x05 completion status succeed, or -1 on error.
 */
static int read_chunk(int uart_fd, uint32_t spi_addr, unsigned char *response,
		      size_t data_size, int *read_retries)
{
	bool burst_started = false;

	for (int attempt = 0; attempt <= READ_RETRY_CNT; attempt++) {
		if (attempt > 0) {
			(*read_retries)++;
			ERR_PRINT("\nRetrying read at 0x%08X (attempt %d/%d)\n",
				  spi_addr, attempt, READ_RETRY_CNT);
			/*
			 * A full 4095-byte burst at 115200 baud takes ~356 ms
			 * on the wire plus SPI read overhead; wait 500 ms
			 * before flushing if eflash_read() may still be
			 * transmitting (200 ms otherwise).
			 */
			usleep((burst_started ? 500 : 200) * 1000);
		}
		uart_flush(uart_fd);
		burst_started = false;

		DBG_PRINT("Sending upload header for new round\n");
		if (send_upload_header(uart_fd, UPLOAD_HEADER_SRAM_ADDRESS,
				       spi_addr, data_size) != 0) {
			return -1;
		}
		if (wait_for_response(uart_fd, WRITE_DATA_TO_SRAM,
				      RESPONSE_TIMEOUT) != 0) {
			ERR_PRINT(
				"\nFailed to receive expected response for upload header\n");
			continue;
		}

		int cmd_rc = set_cmd_sel_once(uart_fd, RTS_CMD_FLASH_READ);
		if (cmd_rc < 0) {
			return -1;
		}
		if (cmd_rc > 0) {
			continue;
		}

		burst_started = true;
		if (send_packet_b(uart_fd, START_FRAME_TO_WRITE_TO_FLASH,
				  UPLOAD_FUNCTION_POINTER) != 0) {
			return -1;
		}
		if (wait_for_response(uart_fd, 0x06, RESPONSE_TIMEOUT) != 0) {
			ERR_PRINT(
				"\nFailed to receive expected response (first 0x06)\n");
			continue;
		}

		if (read_exact(uart_fd, response, data_size, 1000) != 0) {
			ERR_PRINT("\nRead data timeout/short read at 0x%08X\n",
				  spi_addr);
			continue;
		}

		unsigned char bootrom_response[2];
		if (read_exact(uart_fd, bootrom_response, 2, 1000) != 0) {
			ERR_PRINT(
				"\nExpected 0x06 0x05 response, received: no data\n");
			continue;
		}
		if (bootrom_response[0] != START_FRAME_TO_WRITE_TO_FLASH ||
		    bootrom_response[1] != SUCCESS_READ_FROM_FLASH) {
			ERR_PRINT(
				"\nExpected 0x06 0x05 response, received: 0x%X 0x%X\n",
				bootrom_response[0], bootrom_response[1]);
			continue;
		}

		usleep(200 * 1000);
		return 0;
	}
	return -1;
}

/* Function: Read EC bin operation */
int read_bin(int uart_fd, uint32_t spi_start, const char *file_name,
	     uint32_t bin_length)
{
	printf("Read Bin operation initiated\n");

	FILE *file = fopen(file_name, "wb");
	if (!file) {
		perror("Failed to open binary file");
		return -1;
	}
	size_t total_bytes_get = 0;
	int read_retries = 0;
	ctrl_retries = 0;
#if TOOL_DBG
	uint32_t page_read = 0;
#endif
	uint32_t upload_header_spi_address = spi_start;

	while (total_bytes_get < bin_length) {
		printf(".");
		fflush(stdout);
		size_t remaining_data = bin_length - total_bytes_get;
		size_t data_size_to_read =
			remaining_data > (PAGES_PER_ROUND * PAGE_SIZE - 1) ?
				(PAGES_PER_ROUND * PAGE_SIZE - 1) :
				remaining_data;

		unsigned char response[PAGES_PER_ROUND * PAGE_SIZE];
		if (read_chunk(uart_fd, upload_header_spi_address, response,
			       data_size_to_read, &read_retries) != 0) {
			goto read_bin_err2;
		}

		if (fwrite(response, 1, data_size_to_read, file) !=
		    data_size_to_read) {
			perror("Failed to write binary file");
			goto read_bin_err2;
		}

		total_bytes_get += data_size_to_read;
		DBG_PRINT("Page %u sent successfully. Total bytes sent: %zu\n",
			  page_read + 1, total_bytes_get);
#if TOOL_DBG
		page_read += PAGES_PER_ROUND;
#endif
		/* Update SPI address for next round */
		upload_header_spi_address += data_size_to_read;
		DBG_PRINT("EC successfully processed function pointer.\n");
		/* End loop if this is the final round */
		if (total_bytes_get >= bin_length) {
			break;
		}
	}

	if (fclose(file) != 0) {
		perror("Failed to close binary file");
		file = NULL;
		goto read_bin_err2;
	}
	file = NULL;

	if (set_cmd_sel(uart_fd, 0x00000000) != 0) {
		goto read_bin_err2;
	}

	printf("\nRead bin operation finished.\n");
	printf("Retries: read=%d, bootrom_timeouts=%d, ctrl=%d\n", read_retries,
	       bootrom_timeouts, ctrl_retries);
	return 0;

read_bin_err2:
	out_of_read_bin(uart_fd);
	if (file) {
		fclose(file);
	}
	return -1;
}

void usage_print(const char *progname)
{
	printf("Usage:\n"
	       "    %s --method flash --uart_dev <dev> [flash options]\n"
	       "    %s --method frame --uart_dev <dev> [frame options]\n"
	       "    %s --method wp --uart_dev <dev> [wp options]\n"
	       "    %s --method read_bin --uart_dev <dev> [read_bin options]\n"
	       "    %s --method load_sram --uart_dev <dev> [load_sram options]\n"
	       "Flash options:\n"
	       "  -s, --spi_start <spi_start>: Specifies the SPI flash offset\n"
	       "  -f, --file <binary_file>: File to program with into flash.\n"
	       "Frame options:\n"
	       "  -f, --file <binary_file>: File to program into RAM.\n"
	       "wp options:\n"
	       "  -p, --protect <0|1>: should be 0 to clear write protect,"
	       " 1 to set write protect.\n"
	       "read_bin options:\n"
	       "  -s, --spi_start <spi_start>: Specifies the SPI flash offset\n"
	       "  -f, --file <binary_file>: File to read from flash.\n"
	       "  -o, --bin_length <bin_length>: Range read from flash.\n"
	       "Load SRAM options:\n"
	       "  -f, --file <binary_file>: File to load into SRAM.\n",
	       progname, progname, progname, progname, progname);
}

static void sighandler(int signum)
{
	if (g_uart_fd != -1) {
		restore_uart(g_uart_fd);
		close(g_uart_fd);
	}
	exit(128 + signum);
}

static void register_sigaction(void)
{
	struct sigaction sigact;

	memset(&sigact, 0, sizeof(sigact));
	sigact.sa_handler = sighandler;
	sigemptyset(&sigact.sa_mask);
	sigact.sa_flags = 0;
	sigaction(SIGINT, &sigact, NULL);
	sigaction(SIGTERM, &sigact, NULL);
	sigaction(SIGQUIT, &sigact, NULL);
}

int main(int argc, char *argv[])
{
	const char *method = NULL;
	uint32_t spi_start = 0xFFFFFFFF;
	const char *file_name = NULL;
	const char *uart_device = NULL;
	uint32_t bin_length = 0;
	uint32_t protect = 0xFFFFFFFF;
	int opt, para_err = 0;

	static struct option long_options[] = {
		{ "method", required_argument, 0, 'm' },
		{ "spi_start", optional_argument, 0, 's' },
		{ "file", optional_argument, 0, 'f' },
		{ "uart_device", required_argument, 0, 'u' },
		{ "bin_length", optional_argument, 0, 'o' },
		{ "protect", optional_argument, 0, 'p' },
		{ 0, 0, 0, 0 }
	};

	while ((opt = getopt_long(argc, argv, "m:s:f:u:o:p:", long_options,
				  NULL)) != -1) {
		switch (opt) {
		case 'm':
			method = optarg;
			break;
		case 's':
			spi_start = strtoul(optarg, NULL, 0);
			break;
		case 'f':
			file_name = optarg;
			break;
		case 'u':
			uart_device = optarg;
			break;
		case 'o':
			bin_length = strtoul(optarg, NULL, 0);
			break;
		case 'p':
			protect = strtoul(optarg, NULL, 0);
			break;
		default:
			usage_print(argv[0]);
			return 1;
		}
	}

	if (!method) {
		fprintf(stderr, "Missing '--method' arguments\n");
		usage_print(argv[0]);
		return 1;
	} else if (!uart_device) {
		fprintf(stderr, "Missing '--uart_dev' arguments\n");
		usage_print(argv[0]);
		return 1;
	}

	printf("Method: %s\n", method);
	printf("UART Device: %s\n", uart_device);

	/* Open UART device */
	int uart_fd = open(uart_device, O_RDWR | O_NOCTTY);
	g_uart_fd = uart_fd;
	if (uart_fd == -1) {
		perror("Unable to open UART device");
		return 1;
	}

	/* Configure UART settings */
	if (configure_uart(uart_fd) != 0) {
		close(uart_fd);
		return 1;
	}

	/* Perform UART synchronization */
	if (uart_sync(uart_fd) != 0) {
		fprintf(stderr, "UART sync failed\n");
		goto main_err;
	}

	register_sigaction();

	/* Execute method-based operation */
	if (strcmp(method, "flash") == 0) {
		if (!file_name) {
			fprintf(stderr, "Flash missing file_name arguments\n");
			para_err = 1;
		}
		if (spi_start == 0xFFFFFFFF) {
			fprintf(stderr, "Flash missing spi_start arguments\n");
			para_err = 1;
		}
		if (para_err) {
			goto main_err;
		}
		printf("SPI Start: 0x%08X\n", spi_start);
		printf("Binary File: %s\n", file_name);
		if (flash(uart_fd, spi_start, file_name) != 0) {
			fprintf(stderr, "Flash process failed\n");
			goto main_err;
		}
	} else if (strcmp(method, "frame") == 0) {
		if (!file_name) {
			fprintf(stderr, "Frame missing required arguments\n");
			goto main_err;
		}
		printf("Binary File: %s\n", file_name);
		if (frame(uart_fd, file_name) != 0) {
			fprintf(stderr, "Frame process failed\n");
			goto main_err;
		}
	} else if (strcmp(method, "load_sram") == 0) {
		if (!file_name) {
			fprintf(stderr,
				"load_sram missing file_name argument\n");
			goto main_err;
		}
		printf("Binary File: %s\n", file_name);
		if (load_sram(uart_fd, file_name) != 0) {
			fprintf(stderr, "Load SRAM process failed\n");
			goto main_err;
		}
	} else if (strcmp(method, "wp") == 0) {
		if (protect == 0xFFFFFFFF) {
			fprintf(stderr, "WP missing required arguments\n");
			goto main_err;
		}
		printf("Write protect: 0x%08X\n", protect);
		if (write_protect(uart_fd, protect) != 0) {
			fprintf(stderr, "WP process failed\n");
			goto main_err;
		}
	} else if (strcmp(method, "read_bin") == 0) {
		if (!bin_length) {
			fprintf(stderr,
				"Read Bin missing bin_length arguments\n");
			para_err = 1;
		}
		if (!file_name) {
			fprintf(stderr,
				"Read Bin missing file_name arguments\n");
			para_err = 1;
		}
		if (spi_start == 0xFFFFFFFF) {
			fprintf(stderr,
				"Read Bin missing spi_start arguments\n");
			para_err = 1;
		}
		if (para_err) {
			goto main_err;
		}
		printf("SPI Start: 0x%08X\n", spi_start);
		printf("Binary File: %s\n", file_name);
		printf("Bin Length: 0x%08X\n", bin_length);
		if (read_bin(uart_fd, spi_start, file_name, bin_length) != 0) {
			fprintf(stderr, "Read Bin failed\n");
			goto main_err;
		}
	} else {
		fprintf(stderr, "Unknown method: %s\n", method);
		goto main_err;
	}

	restore_uart(uart_fd);
	close(uart_fd);
	return 0;

main_err:
	restore_uart(uart_fd);
	close(uart_fd);
	return 1;
}
