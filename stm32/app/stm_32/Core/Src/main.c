/*
 * Telematics firmware (STM32F410RB) - variants v1..v5, selected at build time.
 * Behaviour mirrors src/common/tbmsim.c.
 *
 *   FW_VARIANT 1 : known-good baseline (slot A, COMMITTED)
 *   FW_VARIANT 2 : drops frame 2 of 0x1A2 on every 3rd command (receiver crash)
 *   FW_VARIANT 3 : good update, all frames complete
 *   FW_VARIANT 4 : "sneaky" - perfect frames, target 120 rpm / accel 500
 *   FW_VARIANT 5 : "drift"  - legal values, 0x1B0 at 10x rate, jumpy speed
 *
 * Frame format:
 * A5 | ID_H ID_L | LEN | SEQ | MF | DATA | CRC_H CRC_L | 5A
 * CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF
 */

#include "main.h"
#include "usart.h"
#include "gpio.h"
#include "ota_rx.h"
#include "pi_link.h"
#include <stdint.h>
#include <string.h>

/* ---- Select the variant here (or pass -DFW_VARIANT=n in the build) ---- */
#ifndef FW_VARIANT
#define FW_VARIANT          1
#endif

#if (FW_VARIANT < 1) || (FW_VARIANT > 5)
#error "FW_VARIANT must be 1..5"
#endif

/* ---- v2 fault family (only used when FW_VARIANT == 2) -------------------
 *  FW_FAULT 1 (v2a)  missing frame : 0x1A2 frame 2 dropped every 3rd command (original v2)
 *           2 (v2b)  rate burst    : 20 back-to-back 0x1B0 frames every 3 s
 *           3 (v2c)  out-of-range  : 0x1A2 target_rpm = 400 (legal 0..120)
 *           4 (v2d)  wrong sequence: heartbeat SEQ jumps by 7 every 10th frame
 *           5 (v2e)  stuck/silent  : heartbeat stops 4 s after boot, rest continues
 *           6 (v2f)  malformed len : every 20th heartbeat has LEN = 12 (legal 0..8)
 */
#ifndef FW_FAULT
#define FW_FAULT            1
#endif
#if (FW_VARIANT == 2) && ((FW_FAULT < 1) || (FW_FAULT > 6))
#error "FW_FAULT must be 1..6"
#endif
#if (FW_VARIANT == 2)
#define FAULT_ON(n)         (FW_FAULT == (n))
#else
#define FAULT_ON(n)         (0)
#endif

/* Protocol constants */
#define SOF                 0xA5
#define EOF_BYTE            0x5A
#define MAX_DATA            8

#define ID_HEARTBEAT        0x100
#define ID_REMOTE_CMD       0x1A2
#define ID_CONN_STATUS      0x1B0
#define ID_UPDATE_STATUS    0x1F0

#define VERSION_MAJOR       FW_VARIANT
#if (FW_VARIANT == 2)
#define VERSION_MINOR       (FW_FAULT - 1)     /* v2.0 = 2a ... v2.5 = 2f */
#else
#define VERSION_MINOR       0
#endif
const uint8_t ota_fw_variant = FW_VARIANT;

#define UPD_IDLE            0
#define UPD_DOWNLOADED      1
#define UPD_PENDING         2
#define UPD_COMMITTED       3

/* Timing */
#define HEARTBEAT_PERIOD_MS 100
#define REMOTE_PERIOD_MS    2000
#define UPDATE_PERIOD_MS    1000
#if (FW_VARIANT == 5)
#define CONN_PERIOD_MS      20      /* v5 fault: 10x message rate */
#else
#define CONN_PERIOD_MS      200
#endif

/* Command values (same as tbmsim) */
#if (FW_VARIANT == 4)
#define CMD_TARGET_RPM      120     /* v4 fault: full speed ...        */
#define CMD_ACCEL_RPM_S     500     /* ... and huge acceleration       */
#else
#define CMD_TARGET_RPM      60
#define CMD_ACCEL_RPM_S     30
#endif
#define CMD_SPEED_LIMIT     80
#define CMD_PROFILE_ID      2
#define CMD_TORQUE_PCT      70
#define V2_DROP_EVERY       3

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

/* Remote command counters */
static uint32_t req_id = 0;
static uint32_t rc_count = 0;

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
        {
            static uint8_t hb_count = 0;
            if (FAULT_ON(4) && (++hb_count % 10u) == 0u)
                seq_heartbeat = (uint8_t)(seq_heartbeat + 7u);   /* v2d: SEQ jumps */
            return seq_heartbeat++;
        }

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

    HAL_StatusTypeDef st = HAL_UART_Transmit(&huart2, frame, index, 100);
    pi_link_tx(frame, index);                 /* same bytes to the Pi on USART1 */
    return st;
}

/*
 * Heartbeat ID 0x100, period 100 ms
 * DATA: 0 ver major, 1 ver minor, 2-5 uptime ms (LE), 6 health bits, 7 active slot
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

    data[6] = 0x03;          /* application OK, link OK */
    data[7] = (uint8_t)ota_running_slot();

#if (FW_VARIANT == 2) && (FW_FAULT == 6)
    {
        static uint8_t hb_n = 0;
        if (++hb_n % 20u == 0u)
        {
            /* v2f: declare LEN = 12 but send 8 data bytes (valid CRC over what is sent) */
            uint8_t f[17];
            uint8_t k = 0;
            f[k++] = SOF; f[k++] = (uint8_t)(ID_HEARTBEAT >> 8); f[k++] = (uint8_t)ID_HEARTBEAT;
            f[k++] = 12; f[k++] = NextSequence(ID_HEARTBEAT); f[k++] = 0x01;
            for (uint8_t i = 0; i < 8; i++) f[k++] = data[i];
            uint16_t c = CRC16_CCITT_FALSE(&f[1], (uint16_t)(k - 1));
            f[k++] = (uint8_t)(c >> 8); f[k++] = (uint8_t)c; f[k++] = EOF_BYTE;
            if (HAL_UART_Transmit(&huart2, f, k, 100) != HAL_OK)
                Error_Handler();
            pi_link_tx(f, k);
            return;
        }
    }
#endif

    if (SendFrame(ID_HEARTBEAT, 8, 0x01, data) != HAL_OK)
        Error_Handler();
}

/*
 * Connection status ID 0x1B0, period CONN_PERIOD_MS (200 ms; 20 ms on v5)
 * DATA: 0-1 GPS speed x10 (LE), 2 link quality, 3 connected, 4 board temp, 5 reserved
 */
static void SendConnectionStatus(void)
{
    uint8_t data[6] = {0};

#if (FW_VARIANT == 5)
    /* v5 fault: legal range, but a jumpy speed field */
    uint16_t gps_speed = (uint16_t)(200u + (rc_count * 7919u + HAL_GetTick() / 20u) % 400u);
#else
    uint16_t gps_speed = 425;
#endif
    uint8_t link_quality = 87;
    uint8_t connected = 1;
    int8_t temperature = 36;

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
 * Remote command ID 0x1A2, four frames every 2000 ms (MF 0x04,0x14,0x24,0x34)
 * v2 fault: frame 2 is skipped on every V2_DROP_EVERY-th command. SEQ only
 * advances for frames actually sent, so the gap is visible only as a missing
 * frame index.
 */
static void SendRemoteCommand(void)
{
    uint8_t data[8] = {0};

    req_id++;
    rc_count++;

int drop2 = FAULT_ON(1) && ((rc_count % V2_DROP_EVERY) == 0);

    /* Frame 0: request ID, drive mode, eco flag, speed limit */
    data[0] = (uint8_t)req_id;
    data[1] = (uint8_t)(req_id >> 8);
    data[2] = (uint8_t)(req_id >> 16);
    data[3] = (uint8_t)(req_id >> 24);
    data[4] = 1;                                /* drive */
    data[5] = 0;                                /* eco off */
    data[6] = (uint8_t)CMD_SPEED_LIMIT;
    data[7] = (uint8_t)(CMD_SPEED_LIMIT >> 8);

    if (SendFrame(ID_REMOTE_CMD, 8, 0x04, data) != HAL_OK)
        Error_Handler();

    /* Frame 1: target RPM, acceleration, flags */
    memset(data, 0, sizeof(data));
    uint16_t target_rpm = FAULT_ON(3) ? 400u : (uint16_t)CMD_TARGET_RPM;   /* v2c: out of range */
    data[0] = (uint8_t)target_rpm;
    data[1] = (uint8_t)(target_rpm >> 8);
    data[2] = (uint8_t)CMD_ACCEL_RPM_S;
    data[3] = (uint8_t)(CMD_ACCEL_RPM_S >> 8);
    data[4] = 0;                                /* reverse off */

    if (SendFrame(ID_REMOTE_CMD, 8, 0x14, data) != HAL_OK)
        Error_Handler();

    /* Frame 2: profile ID and torque percentage */
    if (!drop2)
    {
        memset(data, 0, sizeof(data));
        data[0] = CMD_PROFILE_ID;
        data[1] = CMD_TORQUE_PCT;

        if (SendFrame(ID_REMOTE_CMD, 8, 0x24, data) != HAL_OK)
            Error_Handler();
    }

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
 * Update status ID 0x1F0, on state change + every 1000 ms
 * DATA: 0 update state, 1 version major, 2 version minor, 3 active slot
 */
static void SendUpdateStatus(void)
{
    uint8_t data[4] = {0};

    data[0] = current_update_state;
    data[1] = VERSION_MAJOR;
    data[2] = VERSION_MINOR;
    data[3] = (uint8_t)ota_running_slot();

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
    ota_init();
    pi_link_init(VERSION_MAJOR, VERSION_MINOR);   /* USART1: Pi link + 0x7E0 guard commands */

    uint32_t last_heartbeat = HAL_GetTick();
    uint32_t last_connection = HAL_GetTick();
    uint32_t last_remote = HAL_GetTick();
    uint32_t last_update = HAL_GetTick();

    while (1)
    {
        ota_poll();
        pi_link_poll();                       /* apply ACCEPT / ROLLBACK from the Pi */
        current_update_state = ota_update_state();
        if (ota_session_active()) continue;   /* telemetry paused during transfer */

        uint32_t now = HAL_GetTick();

        if ((uint32_t)(now - last_heartbeat) >= HEARTBEAT_PERIOD_MS)
        {
            last_heartbeat = now;
            if (!(FAULT_ON(5) && now > 4000u))      /* v2e: heartbeat goes silent 4 s after boot (inside the 8 s trial) */
                SendHeartbeat();
        }

        if ((uint32_t)(now - last_connection) >= CONN_PERIOD_MS)
        {
            last_connection = now;
            SendConnectionStatus();
            if (FAULT_ON(2))                          /* v2b: burst of extra 0x1B0 every 3 s */
            {
                static uint32_t last_burst = 0;
                if ((uint32_t)(now - last_burst) >= 3000u)
                {
                    last_burst = now;
                    for (int b = 0; b < 20; b++)
                        SendConnectionStatus();
                }
            }
        }

        if ((uint32_t)(now - last_remote) >= REMOTE_PERIOD_MS)
        {
            last_remote = now;
            SendRemoteCommand();
        }

        if (!update_status_initialized ||
            (current_update_state != last_sent_update_state) ||
            ((uint32_t)(now - last_update) >= UPDATE_PERIOD_MS))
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
