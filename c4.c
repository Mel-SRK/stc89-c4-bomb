#include <8051.h>
#include <stdint.h>

/*
 * Safe C4-style prop effect for STC89C52/8051 boards.
 * Features: countdown on 8-digit 7-seg display, accelerating beep,
 * and full 8x8 LED matrix pulse. No hazardous output is driven.
 */

#define FOSC_HZ 11059200UL
#define TIMER0_RELOAD (65536UL - (FOSC_HZ / 12UL / 1000UL))

#define START_SECONDS 45
#define MODE_COUNTDOWN 0
#define MODE_INPUT     1
#define MODE_DEFUSED   2
#define MODE_ALARM     3

#define PASS_LEN 7

#define BEEP_ACTIVE 0
#define BEEP_IDLE   1

#define KEY_INC_EVENT   0x01
#define KEY_DEC_EVENT   0x02
#define KEY_OK_EVENT    0x04
#define KEY_CLEAR_EVENT 0x08

#define SEG_PORT P0

/* 74HC138 digit select: P2.2=A, P2.3=B, P2.4=C. */
__sbit __at (0xA2) LSA;
__sbit __at (0xA3) LSB;
__sbit __at (0xA4) LSC;

/* Buzzer is active-low on this project. Change this pin if your wiring differs. */
__sbit __at (0xA5) BEEP;

/* 74HC595 for the onboard 8x8 dot matrix rows. */
__sbit __at (0xB4) DOT_SER;
__sbit __at (0xB6) DOT_SRCLK;
__sbit __at (0xB5) DOT_RCLK;

/* Four independent active-low keys, matching the existing Key module. */
__sbit __at (0xB1) KEY_INC;   /* P3.1: digit + */
__sbit __at (0xB0) KEY_DEC;   /* P3.0: digit - */
__sbit __at (0xB2) KEY_OK;    /* P3.2: confirm */
__sbit __at (0xB3) KEY_CLEAR; /* P3.3: clear / reset */

static uint8_t seg_digit[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66,
    0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

#define SEG_BLANK 0x00
#define SEG_DASH  0x40
#define SEG_C     0x39
#define SEG_D     0x5E
#define SEG_E     0x79
#define SEG_F     0x71
#define SEG_R     0x50
#define SEG_S     0x6D
#define SEG_U     0x3E
#define SEG_DP    0x80

static volatile uint8_t mode = MODE_COUNTDOWN;
static volatile uint8_t seconds_left = START_SECONDS;
static volatile uint8_t flash_on = 0;
static volatile uint8_t key_event = 0;

static volatile uint16_t second_ms = 0;
static volatile uint16_t beep_ms = 0;
static volatile uint16_t beep_left_ms = 0;
static volatile uint16_t dot_left_ms = 0;
static volatile uint16_t flash_ms = 0;
static volatile uint16_t error_left_ms = 0;

static uint8_t passcode[PASS_LEN] = {7, 3, 5, 5, 6, 0, 8};
static uint8_t input_digits[PASS_LEN];
static uint8_t input_pos = 0;
static uint8_t input_digit = 0;
static uint8_t display_seg[8];

static void hc595_write(uint8_t dat)
{
    uint8_t i;

    for (i = 0; i < 8; i++) {
        DOT_SRCLK = 0;
        DOT_SER = (dat & 0x80) ? 1 : 0;
        dat <<= 1;
        DOT_SRCLK = 1;
    }

    DOT_RCLK = 0;
    DOT_RCLK = 1;
    DOT_RCLK = 0;
}

static void dot_rows_off(void)
{
    hc595_write(0x00);
}

static void select_digit(uint8_t pos)
{
    uint8_t code;

    /*
     * The common Puzhong-style 74HC138 mapping selects the leftmost digit
     * with CBA=111 and the rightmost digit with CBA=000.
     */
    code = 7 - pos;
    LSA = code & 0x01;
    LSB = (code >> 1) & 0x01;
    LSC = (code >> 2) & 0x01;
}

static void display_countdown(void)
{
    uint8_t tens;
    uint8_t ones;

    tens = seconds_left / 10;
    ones = seconds_left % 10;

    display_seg[0] = SEG_C;
    display_seg[1] = seg_digit[4];
    display_seg[2] = SEG_BLANK;
    display_seg[3] = SEG_BLANK;
    display_seg[4] = seg_digit[0];
    display_seg[5] = seg_digit[0] | SEG_DP;
    display_seg[6] = seg_digit[tens];
    display_seg[7] = seg_digit[ones];
}

static void display_finished(void)
{
    uint8_t i;

    if (flash_on) {
        for (i = 0; i < 8; i++) {
            display_seg[i] = seg_digit[0];
        }
    } else {
        for (i = 0; i < 8; i++) {
            display_seg[i] = SEG_BLANK;
        }
    }
}

static void display_input(void)
{
    uint8_t i;

    for (i = 0; i < PASS_LEN; i++) {
        if (i < input_pos) {
            display_seg[i] = seg_digit[input_digits[i]];
        } else if (i == input_pos) {
            display_seg[i] = seg_digit[input_digit] | SEG_DP;
        } else {
            display_seg[i] = SEG_DASH;
        }
    }

    display_seg[7] = SEG_BLANK;
}

static void display_defused(void)
{
    display_seg[0] = SEG_D;
    display_seg[1] = SEG_E;
    display_seg[2] = SEG_F;
    display_seg[3] = SEG_U;
    display_seg[4] = SEG_S;
    display_seg[5] = SEG_E;
    display_seg[6] = SEG_D;
    display_seg[7] = SEG_BLANK;
}

static void display_error(void)
{
    display_seg[0] = SEG_BLANK;
    display_seg[1] = SEG_BLANK;
    display_seg[2] = SEG_E;
    display_seg[3] = SEG_R;
    display_seg[4] = SEG_R;
    display_seg[5] = SEG_BLANK;
    display_seg[6] = SEG_BLANK;
    display_seg[7] = SEG_BLANK;
}

static uint16_t beep_interval_ms(void)
{
    if (seconds_left > 40) return 1000;
    if (seconds_left > 35) return 900;
    if (seconds_left > 30) return 800;
    if (seconds_left > 25) return 650;
    if (seconds_left > 20) return 500;
    if (seconds_left > 15) return 380;
    if (seconds_left > 10) return 280;
    if (seconds_left > 5)  return 190;
    if (seconds_left > 2)  return 120;
    return 80;
}

static void reset_input(void)
{
    uint8_t i;

    input_pos = 0;
    input_digit = 0;
    for (i = 0; i < PASS_LEN; i++) {
        input_digits[i] = 0;
    }
}

static void enter_alarm(void)
{
    mode = MODE_ALARM;
    flash_on = 1;
    flash_ms = 0;
    beep_ms = 0;
    beep_left_ms = 0;
    dot_left_ms = 0;
    error_left_ms = 0;
    display_finished();
}

static void enter_defused(void)
{
    mode = MODE_DEFUSED;
    flash_on = 0;
    beep_ms = 0;
    beep_left_ms = 0;
    dot_left_ms = 0;
    error_left_ms = 0;
    BEEP = BEEP_IDLE;
    display_defused();
}

static void enter_error(void)
{
    reset_input();
    mode = MODE_COUNTDOWN;
    error_left_ms = 700;
    beep_left_ms = 450;
    dot_left_ms = 0;
    display_error();
}

static void reset_game(void)
{
    reset_input();
    mode = MODE_COUNTDOWN;
    seconds_left = START_SECONDS;
    flash_on = 0;
    second_ms = 0;
    beep_ms = 0;
    beep_left_ms = 0;
    dot_left_ms = 0;
    flash_ms = 0;
    error_left_ms = 0;
    BEEP = BEEP_IDLE;
    display_countdown();
}

static void update_countdown_logic(void)
{
    uint16_t interval;

    interval = beep_interval_ms();

    beep_ms++;
    if (beep_ms >= interval) {
        beep_ms = 0;
        beep_left_ms = (seconds_left <= 5) ? 35 : 55;
        dot_left_ms = (seconds_left <= 5) ? 90 : 60;
    }

    if (dot_left_ms > 0) {
        dot_left_ms--;
    }

    if (error_left_ms > 0) {
        error_left_ms--;
        if (error_left_ms == 0 && mode == MODE_COUNTDOWN) {
            display_countdown();
        }
    }

    second_ms++;
    if (second_ms >= 1000) {
        second_ms = 0;

        if (seconds_left > 0) {
            seconds_left--;
        }

        if (seconds_left == 0) {
            enter_alarm();
        } else if (mode == MODE_INPUT) {
            display_input();
        } else if (error_left_ms == 0) {
            display_countdown();
        }
    }
}

static void update_alarm_logic(void)
{
    flash_ms++;
    if (flash_ms >= 120) {
        flash_ms = 0;
        flash_on = !flash_on;
        display_finished();
    }
}

static void update_buzzer(void)
{
    if (mode == MODE_DEFUSED) {
        BEEP = BEEP_IDLE;
        return;
    }

    if (mode == MODE_ALARM) {
        BEEP = flash_on ? BEEP_ACTIVE : BEEP_IDLE;
        return;
    }

    if (beep_left_ms > 0) {
        BEEP = BEEP_ACTIVE;
        beep_left_ms--;
    } else {
        BEEP = BEEP_IDLE;
    }
}

static void refresh_digit(uint8_t pos)
{
    SEG_PORT = 0x00;
    dot_rows_off();
    select_digit(pos);
    SEG_PORT = display_seg[pos];
}

static void refresh_dot_row(uint8_t row)
{
    SEG_PORT = 0x00;
    dot_rows_off();

    /*
     * P0 is shared by the 7-seg display and the LED matrix columns.
     * Full-matrix pulses keep P0 at 0x00, avoiding 7-seg ghosting.
     */
    if ((mode == MODE_ALARM && flash_on) ||
        ((mode == MODE_COUNTDOWN || mode == MODE_INPUT) && dot_left_ms > 0)) {
        hc595_write(0x80 >> row);
    }
}

static void refresh_scan(void)
{
    static uint8_t slot = 0;

    if (slot < 8) {
        refresh_digit(slot);
    } else {
        refresh_dot_row(slot - 8);
    }

    slot++;
    if (slot >= 16) {
        slot = 0;
    }
}

static uint8_t read_key_raw(void)
{
    uint8_t raw;

    raw = 0;
    if (KEY_INC == 0) raw |= KEY_INC_EVENT;
    if (KEY_DEC == 0) raw |= KEY_DEC_EVENT;
    if (KEY_OK == 0) raw |= KEY_OK_EVENT;
    if (KEY_CLEAR == 0) raw |= KEY_CLEAR_EVENT;

    return raw;
}

static void scan_keys_1ms(void)
{
    static uint8_t scan_ms = 0;
    static uint8_t last_raw = 0;
    static uint8_t stable_raw = 0;
    static uint8_t same_count = 0;
    uint8_t raw;
    uint8_t pressed;

    scan_ms++;
    if (scan_ms < 10) {
        return;
    }
    scan_ms = 0;

    raw = read_key_raw();
    if (raw == last_raw) {
        if (same_count < 3) {
            same_count++;
        } else if (raw != stable_raw) {
            pressed = raw & ~stable_raw;
            stable_raw = raw;
            key_event |= pressed;
        }
    } else {
        last_raw = raw;
        same_count = 0;
    }
}

static void start_input(void)
{
    reset_input();
    mode = MODE_INPUT;
    error_left_ms = 0;
    display_input();
}

static void validate_password(void)
{
    uint8_t i;
    uint8_t correct;

    correct = 1;
    for (i = 0; i < PASS_LEN; i++) {
        if (input_digits[i] != passcode[i]) {
            correct = 0;
        }
    }

    if (correct) {
        enter_defused();
    } else {
        enter_error();
    }
}

static void submit_digit(void)
{
    input_digits[input_pos] = input_digit;
    input_pos++;

    if (input_pos >= PASS_LEN) {
        validate_password();
    } else {
        input_digit = 0;
        display_input();
    }
}

static void cancel_input(void)
{
    reset_input();
    mode = MODE_COUNTDOWN;
    error_left_ms = 0;
    display_countdown();
}

static void handle_key_event(uint8_t event)
{
    if (event == 0) {
        return;
    }

    if (mode == MODE_DEFUSED || mode == MODE_ALARM) {
        if (event & KEY_CLEAR_EVENT) {
            reset_game();
        }
        return;
    }

    if (error_left_ms > 0) {
        return;
    }

    if (event & KEY_CLEAR_EVENT) {
        if (mode == MODE_INPUT) {
            cancel_input();
        } else {
            reset_game();
        }
        return;
    }

    if (mode == MODE_COUNTDOWN) {
        start_input();
    }

    if (mode != MODE_INPUT) {
        return;
    }

    if (event & KEY_INC_EVENT) {
        input_digit++;
        if (input_digit >= 10) {
            input_digit = 0;
        }
        display_input();
    }

    if (event & KEY_DEC_EVENT) {
        if (input_digit == 0) {
            input_digit = 9;
        } else {
            input_digit--;
        }
        display_input();
    }

    if (event & KEY_OK_EVENT) {
        submit_digit();
    }
}

void timer0_isr(void) __interrupt(1)
{
    TH0 = (uint8_t)(TIMER0_RELOAD >> 8);
    TL0 = (uint8_t)(TIMER0_RELOAD & 0xFF);

    if (mode == MODE_COUNTDOWN || mode == MODE_INPUT) {
        update_countdown_logic();
    } else if (mode == MODE_ALARM) {
        update_alarm_logic();
    }

    update_buzzer();
    scan_keys_1ms();
    refresh_scan();
}

static void timer0_init(void)
{
    TMOD = (TMOD & 0xF0) | 0x01;
    TH0 = (uint8_t)(TIMER0_RELOAD >> 8);
    TL0 = (uint8_t)(TIMER0_RELOAD & 0xFF);
    ET0 = 1;
    EA = 1;
    TR0 = 1;
}

void main(void)
{
    uint8_t event;

    BEEP = BEEP_IDLE;
    DOT_SER = 0;
    DOT_SRCLK = 0;
    DOT_RCLK = 0;
    KEY_INC = 1;
    KEY_DEC = 1;
    KEY_OK = 1;
    KEY_CLEAR = 1;
    SEG_PORT = 0x00;
    dot_rows_off();

    display_countdown();
    timer0_init();

    while (1) {
        if (key_event != 0) {
            EA = 0;
            event = key_event;
            key_event = 0;
            EA = 1;
            handle_key_event(event);
        }
    }
}
