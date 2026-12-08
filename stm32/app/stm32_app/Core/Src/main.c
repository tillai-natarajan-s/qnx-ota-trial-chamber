/*
 * Frame format:
 * A5 | ID_H ID_L | LEN | SEQ | MF | DATA | CRC_H CRC_L | 5A
 *
 * CRC-16/CCITT-FALSE:
 * Polynomial 0x1021, initial value 0xFFFF
 */

#include "main.h"
#include "usart.h"
#include "gpio.h"
#include <stdint.h>
#include <string.h>

/* Protocol constants */
#define SOF                 0xA5
#define EOF_BYTE            0x5A
#define MAX_DATA            8

#define ID_HEARTBEAT        0x100
#define ID_REMOTE_CMD       0x1A2
#define ID_CONN_STATUS      0x1B0
#define ID_UPDATE_STATUS    0x1F0

#define VERSION_MAJOR       1
#define VERSION_MINOR       0

#define UPD_IDLE            0
#define UPD_DOWNLOADED      1
#define UPD_PENDING         2
#define UPD_COMMITTED       3

/* Function declarations */
void SystemClock_Config(void);
void Error_Handler(void);

static uint16_t CRC16_CCITT_FALSE(const uint8_t *data, uint16_t len);
static HAL_StatusTypeDef SendFrame(uint16_t id, uint8_t len,
                                   uint8_t mf, const uint8_t *data);

static void SendHeartbeat(void);
static void SendConnectionStatus(void);
static void SendRemoteCommand(void);
static void SendUpdateStatus(void);

/* Independent sequence counters for each message ID */
static uint8_t seq_heartbeat = 0;
static uint8_t seq_remote = 0;
static uint8_t seq_connection = 0;
static uint8_t seq_update = 0;

/* Update status tracking for event-triggered + periodic transmission */
static uint8_t current_update_state = UPD_IDLE;
static uint8_t last_sent_update_state = UPD_IDLE;
static uint8_t update_status_initialized = 0;

/* Get the next sequence number for a message ID */
static uint8_t NextSequence(uint16_t id)
{
    switch (id)
    {
        case ID_HEARTBEAT:
            return seq_heartbeat++;

        case ID_REMOTE_CMD:
            return seq_remote++;

        case ID_CONN_STATUS:
            return seq_connection++;

        case ID_UPDATE_STATUS:
            return seq_update++;

        default:
            return 0;
    }
}

/* CRC-16/CCITT-FALSE */
static uint16_t CRC16_CCITT_FALSE(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0xFFFF;

    for (uint16_t i = 0; i < len; i++)
    {
        crc ^= (uint16_t)data[i] << 8;

        for (uint8_t bit = 0; bit < 8; bit++)
        {
            if (crc & 0x8000)
                crc = (uint16_t)((crc << 1) ^ 0x1021);
            else
                crc = (uint16_t)(crc << 1);
        }
    }

    return crc;
}

/* Construct and transmit one protocol frame */
static HAL_StatusTypeDef SendFrame(uint16_t id,
                                   uint8_t len,
                                   uint8_t mf,
                                   const uint8_t *data)
{
    uint8_t frame[17];
    uint8_t index = 0;

    if (len > MAX_DATA)
        return HAL_ERROR;

    frame[index++] = SOF;

    /* ID is big-endian */
    frame[index++] = (uint8_t)(id >> 8);
    frame[index++] = (uint8_t)id;

    frame[index++] = len;
    frame[index++] = NextSequence(id);
    frame[index++] = mf;

    for (uint8_t i = 0; i < len; i++)
        frame[index++] = data[i];

    /* CRC covers ID through the final data byte */
    uint16_t crc = CRC16_CCITT_FALSE(&frame[1], 5 + len);

    frame[index++] = (uint8_t)(crc >> 8);
    frame[index++] = (uint8_t)crc;

    frame[index++] = EOF_BYTE;

    return HAL_UART_Transmit(&huart2, frame, index, 100);
}

/*
 * Heartbeat ID 0x100
 * Period: 100 ms
 *
 * DATA:
 * 0: version major
 * 1: version minor
 * 2-5: uptime milliseconds, little-endian
 * 6: health bits
 * 7: active slot
 */
static void SendHeartbeat(void)
{
    uint32_t uptime = HAL_GetTick();
    uint8_t data[8] = {0};

    data[0] = VERSION_MAJOR;
    data[1] = VERSION_MINOR;

    data[2] = (uint8_t)uptime;
    data[3] = (uint8_t)(uptime >> 8);
    data[4] = (uint8_t)(uptime >> 16);
    data[5] = (uint8_t)(uptime >> 24);

    /* Test value: application OK, link OK */
    data[6] = 0x03;

    /* Test value: active slot A (0) */
    data[7] = 0;

    if (SendFrame(ID_HEARTBEAT, 8, 0x01, data) != HAL_OK)
        Error_Handler();
}

/*
 * Connection status ID 0x1B0
 * Period: 200 ms
 *
 * DATA:
 * 0-1: GPS speed x10, little-endian
 * 2: link quality
 * 3: connected
 * 4: board temperature
 * 5: reserved
 */
static void SendConnectionStatus(void)
{
    uint8_t data[6] = {0};

    /* Placeholder test values */
    uint16_t gps_speed = 0;
    uint8_t link_quality = 100;
    uint8_t connected = 1;
    int8_t temperature = 25;

    data[0] = (uint8_t)gps_speed;
    data[1] = (uint8_t)(gps_speed >> 8);
    data[2] = link_quality;
    data[3] = connected;
    data[4] = (uint8_t)temperature;
    data[5] = 0;

    if (SendFrame(ID_CONN_STATUS, 6, 0x01, data) != HAL_OK)
        Error_Handler();
}

/*
 * Remote command ID 0x1A2
 * Four frames every 2000 ms
 *
 * MF values: 0x04, 0x14, 0x24, 0x34
 */
static void SendRemoteCommand(void)
{
    uint8_t data[8] = {0};

    /* Frame 0: request ID, drive mode, eco, speed limit */
    uint32_t req_id = 1;
    uint16_t speed_limit = 0;

    data[0] = (uint8_t)req_id;
    data[1] = (uint8_t)(req_id >> 8);
    data[2] = (uint8_t)(req_id >> 16);
    data[3] = (uint8_t)(req_id >> 24);

    data[4] = 0; /* Park */
    data[5] = 0; /* Eco off */
    data[6] = (uint8_t)speed_limit;
    data[7] = (uint8_t)(speed_limit >> 8);

    if (SendFrame(ID_REMOTE_CMD, 8, 0x04, data) != HAL_OK)
        Error_Handler();

    /* Frame 1: target RPM, acceleration, flags */
    memset(data, 0, sizeof(data));

    uint16_t target_rpm = 0;
    uint16_t accel_rpm_s = 0;

    data[0] = (uint8_t)target_rpm;
    data[1] = (uint8_t)(target_rpm >> 8);
    data[2] = (uint8_t)accel_rpm_s;
    data[3] = (uint8_t)(accel_rpm_s >> 8);
    data[4] = 0; /* Reverse off */

    if (SendFrame(ID_REMOTE_CMD, 8, 0x14, data) != HAL_OK)
        Error_Handler();

    /* Frame 2: profile ID and torque percentage */
    memset(data, 0, sizeof(data));

    data[0] = 1; /* Test profile */
    data[1] = 0; /* Test torque percentage */

    if (SendFrame(ID_REMOTE_CMD, 8, 0x24, data) != HAL_OK)
        Error_Handler();

    /* Frame 3: sender timestamp */
    memset(data, 0, sizeof(data));

    uint32_t sender_time = HAL_GetTick();

    data[0] = (uint8_t)sender_time;
    data[1] = (uint8_t)(sender_time >> 8);
    data[2] = (uint8_t)(sender_time >> 16);
    data[3] = (uint8_t)(sender_time >> 24);

    if (SendFrame(ID_REMOTE_CMD, 8, 0x34, data) != HAL_OK)
        Error_Handler();
}

/*
 * Update status ID 0x1F0
 * Period: on state change + every 1000 ms
 *
 * DATA:
 * 0: update state
 * 1: version major
 * 2: version minor
 * 3: active slot (0 = A, 1 = B)
 */
static void SendUpdateStatus(void)
{
    uint8_t data[4] = {0};

    data[0] = current_update_state;
    data[1] = VERSION_MAJOR;
    data[2] = VERSION_MINOR;
    data[3] = 0; /* Slot A */

    if (SendFrame(ID_UPDATE_STATUS, 4, 0x01, data) != HAL_OK)
        Error_Handler();

    last_sent_update_state = current_update_state;
    update_status_initialized = 1;
}

/* Main application */
int main(void)
{
    HAL_Init();

    SystemClock_Config();

    MX_GPIO_Init();
    MX_USART2_UART_Init();

    uint32_t last_heartbeat = HAL_GetTick();
    uint32_t last_connection = HAL_GetTick();
    uint32_t last_remote = HAL_GetTick();
    uint32_t last_update = HAL_GetTick();
    uint32_t last_state_step = HAL_GetTick();

    while (1)
    {
        uint32_t now = HAL_GetTick();

        if ((uint32_t)(now - last_state_step) >= 4000) {
            last_state_step = now;
            current_update_state = (uint8_t)((current_update_state + 1U) & 0x03U);
        }

        if ((uint32_t)(now - last_heartbeat) >= 100)
        {
            last_heartbeat = now;
            SendHeartbeat();
        }

        if ((uint32_t)(now - last_connection) >= 200)
        {
            last_connection = now;
            SendConnectionStatus();
        }

        if ((uint32_t)(now - last_remote) >= 2000)
        {
            last_remote = now;
            SendRemoteCommand();
        }

        if (!update_status_initialized ||
            (current_update_state != last_sent_update_state) ||
            ((uint32_t)(now - last_update) >= 1000))
        {
            last_update = now;
            SendUpdateStatus();
        }
    }
}

/* Clock configuration from your supplied main.c */
void SystemClock_Config(void)
{
    RCC_OscInitTypeDef RCC_OscInitStruct = {0};
    RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

    __HAL_RCC_PWR_CLK_ENABLE();

    __HAL_PWR_VOLTAGESCALING_CONFIG(
        PWR_REGULATOR_VOLTAGE_SCALE1
    );

    RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    RCC_OscInitStruct.HSIState = RCC_HSI_ON;
    RCC_OscInitStruct.HSICalibrationValue =
        RCC_HSICALIBRATION_DEFAULT;

    RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
    RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    RCC_OscInitStruct.PLL.PLLM = 16;
    RCC_OscInitStruct.PLL.PLLN = 320;
    RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV4;
    RCC_OscInitStruct.PLL.PLLQ = 7;

    if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
        Error_Handler();

    RCC_ClkInitStruct.ClockType =
        RCC_CLOCKTYPE_HCLK |
        RCC_CLOCKTYPE_SYSCLK |
        RCC_CLOCKTYPE_PCLK1 |
        RCC_CLOCKTYPE_PCLK2;

    RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
    RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
    RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

    if (HAL_RCC_ClockConfig(
            &RCC_ClkInitStruct,
            FLASH_LATENCY_2) != HAL_OK)
        Error_Handler();
}

/* Stop here if a hardware or UART error occurs */
void Error_Handler(void)
{
    __disable_irq();

    while (1)
    {
    }
}
