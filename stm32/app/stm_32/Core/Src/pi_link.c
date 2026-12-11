#include "main.h"
#include "pi_link.h"
#include "guard_rx.h"
#include "ota_rx.h"

#define RX_RING 256u                     /* power of two */

static UART_HandleTypeDef huart1;
static volatile uint8_t  ring[RX_RING];
static volatile uint16_t ring_head, ring_tail;
static guard_rx_t g_rx, g_rx_vcp;
static uint8_t ver_maj, ver_min;
static uint32_t n_applied, n_ignored;

void USART1_IRQHandler(void)
{
    uint32_t sr = USART1->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE)) {
        uint8_t b = (uint8_t)USART1->DR;               /* SR read then DR read clears ORE */
        uint16_t next = (uint16_t)((ring_head + 1u) & (RX_RING - 1u));
        if (next != ring_tail) { ring[ring_head] = b; ring_head = next; }
    }
}

void pi_link_init(uint8_t major, uint8_t minor)
{
    GPIO_InitTypeDef gi = {0};
    ver_maj = major; ver_min = minor;
    guard_rx_init(&g_rx);
    guard_rx_init(&g_rx_vcp);

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();
    gi.Pin       = GPIO_PIN_9 | GPIO_PIN_10;           /* PA9 TX, PA10 RX */
    gi.Mode      = GPIO_MODE_AF_PP;
    gi.Pull      = GPIO_PULLUP;                         /* RX idles high even if the Pi is unplugged */
    gi.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    gi.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &gi);

    huart1.Instance          = USART1;
    huart1.Init.BaudRate     = 115200;
    huart1.Init.WordLength   = UART_WORDLENGTH_8B;
    huart1.Init.StopBits     = UART_STOPBITS_1;
    huart1.Init.Parity       = UART_PARITY_NONE;
    huart1.Init.Mode         = UART_MODE_TX_RX;
    huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    huart1.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&huart1) != HAL_OK) Error_Handler();

    ring_head = ring_tail = 0;
    USART1->CR1 |= USART_CR1_RXNEIE;
    NVIC_SetPriority(USART1_IRQn, 1);
    NVIC_EnableIRQ(USART1_IRQn);
}

void pi_link_tx(const uint8_t *wire, uint16_t len)
{
    (void)HAL_UART_Transmit(&huart1, (uint8_t *)wire, len, 100);
}

static void handle(guard_rx_t *g, uint8_t b)
{
    uint8_t cmd, vmaj, vmin;
    if (guard_rx_byte(g, b, &cmd, &vmaj, &vmin)) {
        /* act only on a decision about the image that is running now */
        if (vmaj == ver_maj && vmin == ver_min) { n_applied++; ota_guard_cmd(cmd == GC_ACCEPT ? 1u : 2u); }
        else n_ignored++;
    }
}

void pi_link_feed_vcp(uint8_t b) { handle(&g_rx_vcp, b); }

void pi_link_poll(void)
{
    while (ring_tail != ring_head) {
        uint8_t b = ring[ring_tail];
        ring_tail = (uint16_t)((ring_tail + 1u) & (RX_RING - 1u));
        handle(&g_rx, b);
    }
}

uint32_t pi_link_guard_applied(void) { return n_applied; }
uint32_t pi_link_guard_ignored(void) { return n_ignored; }
