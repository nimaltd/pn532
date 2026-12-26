/**
 * @file        test_pn532.c
 * @brief       Host unit tests for pn532, over a reader, an SPI and cards the tests make up.
 *
 * @author      Nima Askari (NimaLTD)
 * @website     https://nimaltd.com
 * @email       nima.askari@gmail.com
 * @github      https://www.github.com/nimaltd
 *
 * @copyright   (c) 2026 Nima Askari (NimaLTD)
 *              SPDX-License-Identifier: Apache-2.0
 *              See LICENSE.md in the project root for the full license text.
 *
 * @note        Time is kept in us. The reader answers over SPI as its user manual has
 *              it: it sleeps after the power came on until its chip select was low for
 *              2 ms, takes a command, says that it has, and later has an answer to be
 *              read, each in a frame with its check bytes and with the lowest bit first.
 *              It calls the cards, does the work of their protocols, and turns its field
 *              off when none is there. The cards sleep after anything they do not like,
 *              one that takes commands ignores all calls until it was without the field
 *              for 5 ms, a phone has another number after that, and an NTAG refuses what
 *              a password covers. The model counts what breaks a rule, such as a frame
 *              with a wrong check byte, a command before the last was answered or an
 *              answer that was not read to its end, and tearDown() fails the test for it.
 *              Every test runs twice: osal_pause() sleeps to the next ms, as with an
 *              RTOS, and does nothing, as bare metal.
 */

/*
 * ****************************************************************************************************
 * Includes
 * ****************************************************************************************************
*/

#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "osal.h"
#include "pn532.h"
#include "unity.h"

/*
 * ****************************************************************************************************
 * Macros
 * ****************************************************************************************************
*/

#define MS              1000U
#define NEVER           UINT64_MAX
#define CARDS           4U
#define NULL_CALLS      23
#define FRAME           300U

/* The longest a card takes for a read, a write, a check of the key and a command. */
#define READ_US         4900U
#define WRITE_US        9900U
#define KEY_US          900U

/* How long the reader waits for a card that is silent, and for one it calls. */
#define SILENT_US       51200U
#define CALL_US         5000U

/* What a card needs with the field on, and without it to forget all. */
#define FIELD_US        5000U

/* What the reader says of an exchange. */
#define SILENT          0x01U
#define FORM            0x13U
#define BAD_KEY         0x14U

/*
 * ****************************************************************************************************
 * Types
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Where a card is, by ISO 14443-3.
 */
typedef enum
{
    CARD_IDLE   = 0, /**< Hears a first call.                         */
    CARD_HALT   = 1, /**< Hears only a call to those that sleep.      */
    CARD_ACTIVE = 2, /**< It was picked, and takes commands.          */
    CARD_TALKS  = 3, /**< It speaks ISO 14443-4, and hears no calls.  */

} card_state_t;

/*****************************************************************************************************/
/**
 * @brief A card.
 */
typedef struct
{
    bool         present;         /**< It lies on the reader.                           */
    pn532_card_t kind;            /**< What it is.                                      */
    uint8_t      uid[10];         /**< Its number.                                      */
    uint8_t      uid_len;         /**< 4, 7, 8 or 10.                                   */
    uint8_t      sak;             /**< Its SAK.                                         */
    bool         phone;           /**< It takes another number when the field comes.    */
    uint8_t      version[8];      /**< Its answer to GET_VERSION. All 0 for none.       */
    uint16_t     blocks;          /**< Blocks or pages it has.                          */
    uint8_t      unit;            /**< Bytes in each.                                   */
    uint8_t      memory[256][16]; /**< All of it, with the keys.                        */
    card_state_t state;           /**< Where it is.                                     */
    bool         was_halted;      /**< It sleeps in HALT, and not in IDLE.              */
    int          sector;          /**< The sector of a Classic that is open, or -1.     */
    int          no_read;         /**< A block that may not be read, or -1.             */
    int          no_write;        /**< A block that may not be written, or -1.          */
    int          locked_from;     /**< The first page behind the password.              */
    bool         locked_reads;    /**< Reading them needs it too.                       */
    uint8_t      password[4];     /**< The password.                                    */
    bool         unlocked;        /**< It was given.                                    */
    uint32_t     wrong;           /**< Wrong keys and passwords it got.                 */
    uint32_t     opened;          /**< Sectors that were opened.                        */
    uint32_t     commands;        /**< Commands it took.                                */
    uint16_t     says;            /**< How long its next answer to a command is.        */
    uint32_t     takes;           /**< How long it takes for one, in us.                */

} card_t;

/*****************************************************************************************************/
/**
 * @brief The reader at the other end of the SPI.
 */
typedef struct
{
    bool     present;       /**< Answers at all. Without it every byte reads line.   */
    uint8_t  line;          /**< What the data line reads with no reader on it.      */
    uint8_t  chip;          /**< What it says it is.                                 */
    uint64_t ready;         /**< When it hears for the first time.                   */
    bool     asleep;        /**< Until its chip select was low for a while.          */
    bool     sam;           /**< It was told to work for itself alone.               */
    uint8_t  stuck;         /**< 1 takes commands and answers none, 2 takes none.    */
    uint8_t  retries;       /**< How often it calls again. 0xFF for ever.            */
    bool     field;         /**< The field is on.                                    */
    uint64_t field_off;     /**< When it went off.                                   */
    int      listed;        /**< The card it has picked, or -1.                      */
    uint8_t  type;          /**< And its type.                                       */

    bool     selected;      /**< Chip select is low.                                 */
    uint64_t selected_at;   /**< Since when.                                         */
    uint8_t  what;          /**< What the transfer is for, its first byte.           */
    uint16_t at;            /**< Bytes of it so far.                                 */

    uint8_t  in[FRAME];     /**< What is being sent to it.                           */
    uint16_t in_len;        /**< How many bytes.                                     */
    uint8_t  old[FRAME];    /**< An answer from before, to be read first.            */
    uint16_t old_len;       /**< How long it is, or 0.                               */
    uint64_t taken_at;      /**< When it says that it took the command, or NEVER.    */
    uint8_t  out[FRAME];    /**< Its answer.                                         */
    uint16_t out_len;       /**< How long it is, or 0.                               */
    uint64_t out_at;        /**< When it is there.                                   */
    uint32_t delay;         /**< How long that is after it was seen to be taken.     */
    uint8_t  reading;       /**< Which of the three is being read, or 0.             */

} reader_t;

/*
 * ****************************************************************************************************
 * Global variables
 * ****************************************************************************************************
*/

static const uint8_t taken_frame[6] = { 0x00U, 0x00U, 0xFFU, 0x00U, 0xFFU, 0x00U };

static pn532_t           reader;
static SPI_HandleTypeDef hspi;
static GPIO_TypeDef      port;
static reader_t          chip;
static card_t            cards[CARDS];

static uint64_t now;
static bool     rtos;
static uint32_t pauses;
static uint32_t transfers;
static uint32_t fail_transfer;
static bool     faulty;

static uint32_t exchanges;
static uint32_t bad_exchange;
static uint32_t bad_count;
static uint32_t bad_other;
static uint8_t  odd_len;
static uint8_t  bad_status;
static bool     bad_answer;
static uint32_t leave_at;
static uint8_t  no_through;
static uint32_t frames;
static uint32_t flip_frame;
static uint16_t flip_bit;
static bool     spoiled;
static uint32_t noise;

static uint32_t    breaks;
static const char  *broke;

static uint32_t asserts;
static bool     assert_expected;
static jmp_buf  assert_jump;

/*
 * ****************************************************************************************************
 * The cards
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Remember that the library broke a rule.
 */
static void rule(bool kept, const char *what)
{
    if (!kept)
    {
        breaks++;
        broke = what;
    }
}

/*****************************************************************************************************/
/**
 * @brief The next of a row of numbers that look like chance, the same in every run.
 */
static uint32_t chance(void)
{
    noise = (noise * 1103515245U) + 12345U;

    return (noise >> 16) & 0x7FFFU;
}

/*****************************************************************************************************/
/**
 * @brief Go to sleep, over an error or as told.
 */
static void fall_asleep(card_t *card)
{
    card->state    = card->was_halted ? CARD_HALT : CARD_IDLE;
    card->sector   = -1;
    card->unlocked = false;
}

/*****************************************************************************************************/
/**
 * @brief The sector of a block, and the block with its keys.
 */
static int sector_of(int block, int *trailer)
{
    int sector = 0;
    int last   = 3;

    while (block > last)
    {
        sector++;
        last += (sector < 32) ? 4 : 16;
    }

    if (trailer != NULL)
    {
        *trailer = last;
    }

    return sector;
}

/*****************************************************************************************************/
/**
 * @brief Is a page of an NTAG behind its password for this?
 */
static bool page_locked(const card_t *card, int page, bool writes)
{
    return !card->unlocked && (page >= card->locked_from) && (writes || card->locked_reads);
}

/*****************************************************************************************************/
/**
 * @brief What a card that takes commands says to one. Each byte tells where it is from.
 */
static uint8_t said(const uint8_t *command, uint16_t len, uint16_t i)
{
    return (uint8_t)(command[i % len] ^ (uint8_t)(i * 7U) ^ (uint8_t)len);
}

/*****************************************************************************************************/
/**
 * @brief Hear one of the commands of the cards with memory, picked. Returns what the reader says.
 */
static uint8_t card_command(card_t *card, const uint8_t *frame, uint16_t len, bool through,
                            uint8_t *bytes, uint16_t *count, uint32_t *delay)
{
    static const uint8_t pack[2] = { 0x12U, 0x34U };

    bool    classic = (card->unit == 16U);
    bool    ntag    = (card->kind >= PN532_CARD_NTAG213) && (card->kind <= PN532_CARD_NTAG216);
    int     block   = frame[1];
    int     trailer = 0;
    uint8_t status  = through ? no_through : FORM;
    bool    good    = false;
    int     i;

    *delay = 500U;

    if (!through && (frame[0] == 0x30U) && (len == 2U))
    {
        good = (block < card->blocks) && (block != card->no_read) &&
               !page_locked(card, block, false) &&
               (!classic || (sector_of(block, &trailer) == card->sector));

        if (good)
        {
            *count = 16U;
            *delay = READ_US;

            for (i = 0; i < 4; i++)
            {
                /* Four pages, and from the first on after the last, or where a password is. */
                int page = (block + i) % card->blocks;

                page = page_locked(card, page, false) ? i : page;
                memcpy(&bytes[4 * i], classic ? &card->memory[block][4 * i] : card->memory[page], 4U);
            }

            if (classic && (block == trailer))
            {
                memset(bytes, 0, 6U);
            }
        }
    }
    else if (!through && classic && ((frame[0] == 0x60U) || (frame[0] == 0x61U)) && (len == 12U))
    {
        rule(memcmp(&frame[8], &card->uid[card->uid_len - 4U], 4U) == 0, "a key with another number");
        rule(block < card->blocks, "a key for a block that is not there");
        (void)sector_of(block, &trailer);
        good   = memcmp(&frame[2], &card->memory[trailer][(frame[0] == 0x60U) ? 0 : 10], 6U) == 0;
        status = BAD_KEY;
        *delay = KEY_US;

        if (good)
        {
            card->sector = sector_of(block, NULL);
            card->opened++;
        }
        else
        {
            card->wrong++;
        }
    }
    else if (!through && classic && (frame[0] == 0xA0U) && (len == 18U))
    {
        good   = (block < card->blocks) && (block != card->no_write) && (block != 0) &&
                 (sector_of(block, NULL) == card->sector);
        *delay = WRITE_US;

        if (good)
        {
            memcpy(card->memory[block], &frame[2], 16U);
        }
    }
    else if (!through && !classic && (frame[0] == 0xA2U) && (len == 6U))
    {
        good   = (block >= 2) && (block < card->blocks) && (block != card->no_write) &&
                 !page_locked(card, block, true);
        *delay = WRITE_US;

        if (good)
        {
            memcpy(card->memory[block], &frame[2], 4U);
        }
    }
    else if (through && ntag && (frame[0] == 0x3AU) && (len == 3U))
    {
        rule((frame[2] >= block) && ((frame[2] - block) < 4), "too many pages for a frame");
        good = (frame[2] < card->blocks) && !page_locked(card, frame[2], false) &&
               ((card->no_read < block) || (card->no_read > frame[2]));

        if (good)
        {
            for (i = block; i <= frame[2]; i++)
            {
                memcpy(&bytes[4 * (i - block)], card->memory[i], 4U);
            }
            *count = (uint16_t)(4 * (i - block));
            *delay = READ_US;
        }
    }
    else if (through && ntag && (frame[0] == 0x1BU) && (len == 5U))
    {
        good = (memcmp(&frame[1], card->password, 4U) == 0);

        if (good)
        {
            card->unlocked = true;
            memcpy(bytes, pack, 2U);
            *count = 2U;
        }
        else
        {
            card->wrong++;
        }
    }
    else if (through && !classic && (frame[0] == 0x60U) && (len == 1U))
    {
        /* The first Ultralight says nothing at all. */
        good   = (card->version[1] != 0U);
        status = good ? status : SILENT;
        memcpy(bytes, card->version, 8U);
        *count = 8U;
    }
    else
    {
        rule(false, "a command the card does not have");
    }

    if (good)
    {
        status = 0U;
    }
    else
    {
        fall_asleep(card);
    }

    return status;
}

/*
 * ****************************************************************************************************
 * The reader
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Turn the field on or off. Cards that were without it for long enough begin anew.
 */
static void chip_field(bool on)
{
    uint8_t i;
    uint8_t k;

    if (on && !chip.field)
    {
        for (i = 0U; i < CARDS; i++)
        {
            if ((now - chip.field_off) >= FIELD_US)
            {
                cards[i].was_halted = false;
                fall_asleep(&cards[i]);

                for (k = 1U; cards[i].phone && (k < 4U); k++)
                {
                    cards[i].uid[k] = (uint8_t)chance();
                }
            }
        }
    }
    else if (!on && chip.field)
    {
        chip.field_off = now;
        chip.listed    = -1;
    }
    else
    {
        /* As it was. */
    }

    chip.field = on;
}

/*****************************************************************************************************/
/**
 * @brief What it is after the power came on.
 */
static void chip_reset(void)
{
    chip_field(false);
    chip.asleep   = true;
    chip.sam      = false;
    chip.retries  = 0xFFU;
    chip.listed   = -1;
    chip.in_len   = 0U;
    chip.old_len  = 0U;
    chip.out_len  = 0U;
    chip.taken_at = NEVER;
    chip.ready    = now;
}

/*****************************************************************************************************/
/**
 * @brief Put a frame together. Returns its length.
 */
static uint16_t chip_frame(uint8_t *frame, uint8_t code, const uint8_t *data, uint16_t len)
{
    uint16_t total = (uint16_t)(len + 2U);
    uint16_t at    = 3U;
    uint8_t  sum;
    uint16_t i;

    memset(frame, 0, FRAME);
    frame[2] = 0xFFU;

    if (total > 255U)
    {
        frame[3] = 0xFFU;
        frame[4] = 0xFFU;
        frame[5] = (uint8_t)(total >> 8);
        frame[6] = (uint8_t)(total & 0xFFU);
        frame[7] = (uint8_t)(0x100U - ((frame[5] + frame[6]) & 0xFFU));
        at       = 8U;
    }
    else
    {
        frame[3] = (uint8_t)total;
        frame[4] = (uint8_t)(0x100U - total);
        at       = 5U;
    }

    frame[at++] = 0xD5U;
    frame[at++] = code;
    sum         = (uint8_t)(0xD5U + code);

    for (i = 0U; i < len; i++)
    {
        frame[at++] = data[i];
        sum         = (uint8_t)(sum + data[i]);
    }

    frame[at++] = (uint8_t)(0x100U - sum);

    return (uint16_t)(at + 1U);
}

/*****************************************************************************************************/
/**
 * @brief The cards that hear a call go to their places. Returns the one that is picked, or -1.
 */
static int chip_call(uint8_t type, const uint8_t *uid, uint8_t uid_len)
{
    int     found = -1;
    uint8_t i;

    for (i = 0U; i < CARDS; i++)
    {
        card_t *card = &cards[i];
        bool   of_type;
        bool   hears;

        of_type = (type == 0x01U) ? (card->kind == PN532_CARD_FELICA) :
                  ((type == 0x03U) ? (card->kind == PN532_CARD_B) : (card->kind <= PN532_CARD_APDU));

        if (!card->present || !of_type)
        {
            /* It hears nothing. */
        }
        else if (type == 0x01U)
        {
            found = (found < 0) ? (int)i : found;
        }
        else if (card->state == CARD_ACTIVE)
        {
            /* An error to it. */
            fall_asleep(card);
        }
        else if (card->state == CARD_TALKS)
        {
            /* No block of its protocol. */
        }
        else
        {
            hears = (card->state == CARD_IDLE) || (uid_len > 0U);

            if (hears && (found < 0) &&
                ((uid_len == 0U) ||
                 ((uid_len == card->uid_len) && (memcmp(uid, card->uid, uid_len) == 0))))
            {
                found = (int)i;
            }
        }
    }

    if ((found >= 0) && (type != 0x01U))
    {
        cards[found].was_halted = (cards[found].state == CARD_HALT);
        cards[found].state      = (cards[found].kind >= PN532_CARD_APDU) ? CARD_TALKS : CARD_ACTIVE;
        cards[found].sector     = -1;
    }

    return found;
}

/*****************************************************************************************************/
/**
 * @brief Call the cards of a type, and pick one. Returns how long it took.
 */
static uint32_t chip_list(const uint8_t *data, uint16_t len, uint8_t *answer, uint16_t *count)
{
    static const uint8_t poll[5] = { 0x00U, 0xFFU, 0xFFU, 0x01U, 0x00U };

    uint8_t  uid[12];
    uint8_t  uid_len = 0U;
    uint8_t  type    = data[1];
    uint32_t delay   = chip.field ? 0U : FIELD_US;
    int      found   = -1;
    uint16_t at;
    uint8_t  try;

    rule((len >= 2U) && (data[0] == 1U), "not one card asked for");
    rule((type == 0x00U) || (type == 0x01U) || (type == 0x03U), "a type nobody asked for");
    rule((type != 0x01U) || ((len == 7U) && (memcmp(&data[2], poll, 5U) == 0)), "a wrong FeliCa call");
    rule((type != 0x03U) || ((len == 3U) && (data[2] == 0U)), "a wrong call of type B");
    rule(chip.retries != 0xFFU, "a call without an end");

    if (type == 0x00U)
    {
        rule((len == 2U) || (len == 6U) || (len == 10U) || (len == 14U), "a number of no length");

        for (at = 2U; at < len; at += 4U)
        {
            bool more = ((uint16_t)(at + 4U) < len);

            rule((data[at] == 0x88U) == more, "a number whose parts are not marked");
            memcpy(&uid[uid_len], &data[at + (more ? 1U : 0U)], more ? 3U : 4U);
            uid_len = (uint8_t)(uid_len + (more ? 3U : 4U));
        }
    }

    chip_field(true);
    chip.listed = -1;

    for (try = 0U; (found < 0) && (try <= chip.retries); try++)
    {
        found  = chip_call(type, uid, uid_len);
        delay += CALL_US;
    }

    answer[0] = (found < 0) ? 0U : 1U;
    *count    = 1U;

    if (found < 0)
    {
        chip_field(false);
    }
    else
    {
        card_t *card = &cards[found];

        chip.listed = found;
        chip.type   = type;
        answer[1]   = 1U;

        if (type == 0x00U)
        {
            answer[2] = 0x00U;
            answer[3] = 0x44U;
            answer[4] = card->sak;
            answer[5] = card->uid_len;
            memcpy(&answer[6], card->uid, card->uid_len);
            *count = (uint16_t)(6U + card->uid_len);

            if (card->kind == PN532_CARD_APDU)
            {
                /* What it can do, of any length. */
                at           = (uint16_t)(1U + (chance() % 20U));
                answer[*count] = (uint8_t)at;
                memset(&answer[*count + 1U], 0x75, at);
                *count = (uint16_t)(*count + at);
            }
        }
        else if (type == 0x03U)
        {
            answer[2] = 0x50U;
            memcpy(&answer[3], card->uid, 4U);
            memset(&answer[7], 0x11, 9U);
            *count = 16U;
        }
        else
        {
            answer[2] = 20U;
            answer[3] = 0x01U;
            memcpy(&answer[4], card->uid, 8U);
            memset(&answer[12], 0x22, 10U);
            *count = 22U;
        }
    }

    return delay;
}

/*****************************************************************************************************/
/**
 * @brief Send something to the card that was picked. Returns how long it took.
 */
static uint32_t chip_exchange(const uint8_t *data, uint16_t len, bool through, uint8_t *answer,
                              uint16_t *count)
{
    card_t   *card  = (chip.listed < 0) ? NULL : &cards[chip.listed];
    uint32_t delay  = SILENT_US;
    uint8_t  status = SILENT;
    uint16_t more   = 0U;
    uint16_t i;

    rule(card != NULL, "words to no card");

    if ((card == NULL) || !card->present || (card->state < CARD_ACTIVE))
    {
        /* Nobody hears it. A FeliCa hears it in any state. */
        if ((card != NULL) && card->present && (card->kind == PN532_CARD_FELICA))
        {
            status = 0U;
        }
    }
    else
    {
        status = 0U;
    }

    if ((status == 0U) && (((exchanges >= bad_exchange) && (exchanges < (bad_exchange + bad_count))) ||
                           (exchanges == bad_other)))
    {
        /* Something was lost on the way there, or on the way back. */
        spoiled = true;
        status  = bad_status;
        delay   = READ_US;

        if (bad_answer && (card->kind < PN532_CARD_APDU))
        {
            (void)card_command(card, data, len, through, &answer[1], &more, &delay);
        }
        if ((card->kind < PN532_CARD_APDU) && !bad_answer)
        {
            fall_asleep(card);
        }
        if ((card->kind >= PN532_CARD_APDU) && !through)
        {
            /* The reader says good bye to it. */
            fall_asleep(card);
        }
        more = 0U;
    }
    else if (status != 0U)
    {
        /* Silence. */
    }
    else if (card->kind < PN532_CARD_APDU)
    {
        status = card_command(card, data, len, through, &answer[1], &more, &delay);
        more   = (status == 0U) ? more : 0U;

        /* An answer that is not of the length that is due, and that the reader lets pass. */
        if (through && (odd_len != 0U))
        {
            status = 0U;
            more   = odd_len;
        }
        delay  = (status == SILENT) ? SILENT_US : delay;
    }
    else if (through)
    {
        /* Say that again. It does, or says that it has said nothing. */
        rule((card->kind == PN532_CARD_B) ? ((len == 2U) && (data[0] == 0xBAU) && (data[1] == 1U)) :
             ((card->kind == PN532_CARD_APDU) && (len == 1U) && (data[0] == 0xB2U)),
             "a block of no protocol");
        more  = (uint16_t)(1U + (chance() % 40U));
        delay = 500U;
        memset(&answer[1], 0xB2, more);
    }
    else
    {
        card->commands++;
        delay = card->takes;
        more  = (card->says > 262U) ? 262U : card->says;

        for (i = 0U; i < more; i++)
        {
            answer[1U + i] = said(data, len, i);
        }

        status = (card->says > 262U) ? 0x40U : 0U;
    }

    answer[0] = status;
    *count    = (uint16_t)(1U + more);

    return delay;
}

/*****************************************************************************************************/
/**
 * @brief Take the frame that was sent.
 */
static void chip_command(void)
{
    static uint8_t answer[FRAME];

    const uint8_t *data  = &chip.in[7];
    uint16_t      total  = chip.in[3];
    uint16_t      len    = 0U;
    uint16_t      count  = 0U;
    uint32_t      delay  = 200U;
    uint8_t       sum    = 0U;
    bool          good;
    uint16_t      i;

    if ((chip.in[3] == 0xFFU) && (chip.in[4] == 0xFFU))
    {
        total = (uint16_t)((chip.in[5] << 8) | chip.in[6]);
        data  = &chip.in[10];
        good  = (total > 255U) && (((chip.in[5] + chip.in[6] + chip.in[7]) & 0xFFU) == 0U);
    }
    else
    {
        good = ((chip.in[3] + chip.in[4]) & 0xFFU) == 0U;
    }

    good = good && (chip.in[0] == 0U) && (chip.in[1] == 0U) && (chip.in[2] == 0xFFU) &&
           (total >= 2U) && (total <= 265U) && (data[-2] == 0xD4U) &&
           (chip.in_len == (uint16_t)((data - chip.in) + total));

    for (i = 0U; good && (i <= total); i++)
    {
        sum = (uint8_t)(sum + data[(int)i - 2]);
    }
    good = good && (sum == 0U) && (data[total - 1U] == 0U);
    len  = (uint16_t)(total - 2U);

    rule(good || faulty, "a frame that is not right");
    rule((chip.out_len == 0U) || faulty, "a command before the last was answered");
    rule(chip.sam || (data[-1] == 0x14U) || faulty, "a command before the reader was set up");

    chip.out_len  = 0U;
    chip.taken_at = NEVER;

    if (good && (chip.stuck != 2U))
    {
        chip.taken_at = now + 300U;

        switch (data[-1])
        {
            case 0x02U:
                rule(len == 0U, "a question with something behind it");
                answer[0] = chip.chip;
                answer[1] = 1U;
                answer[2] = 6U;
                answer[3] = 7U;
                count     = 4U;
                break;

            case 0x14U:
                rule((len == 3U) && (data[0] == 1U) && (data[1] == 0x14U) && (data[2] == 1U),
                     "another way to work");
                chip.sam = true;
                break;

            case 0x32U:
                if (data[0] == 0x01U)
                {
                    rule((len == 2U) && (data[1] == 0U), "another field");
                    chip_field(false);
                }
                else
                {
                    rule((len == 4U) && (data[0] == 0x05U) && (data[1] == 0xFFU) && (data[2] == 1U),
                         "another setting");
                    chip.retries = data[3];
                }
                break;

            case 0x4AU:
            case 0x40U:
            case 0x42U:
                exchanges++;
                if ((leave_at != 0U) && (exchanges >= leave_at))
                {
                    cards[0].present = false;
                }

                if (data[-1] == 0x4AU)
                {
                    delay = chip_list(data, len, answer, &count);
                }
                else if (data[-1] == 0x40U)
                {
                    rule((len > 1U) && (data[0] == 1U), "another card");
                    delay = chip_exchange(&data[1], (uint16_t)(len - 1U), false, answer, &count);
                }
                else
                {
                    delay = chip_exchange(data, len, true, answer, &count);
                }
                break;

            default:
                rule(faulty, "a command the reader does not have");
                break;
        }

        if (chip.stuck == 0U)
        {
            chip.out_len = chip_frame(chip.out, (uint8_t)(data[-1] + 1U), answer, count);
            chip.out_at  = NEVER;
            chip.delay   = delay;
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Which frame there is to be read: 1 an old one, 2 that it took the command, 3 the answer.
 */
static uint8_t chip_has(void)
{
    uint8_t has = 0U;

    if (chip.old_len > 0U)
    {
        has = 1U;
    }
    else if (chip.taken_at != NEVER)
    {
        has = (now >= chip.taken_at) ? 2U : 0U;
    }
    else if ((chip.out_len > 0U) && (now >= chip.out_at))
    {
        has = 3U;
    }
    else
    {
        /* Not yet. */
    }

    return has;
}

/*****************************************************************************************************/
/**
 * @brief One byte each way.
 */
static uint8_t chip_byte(uint8_t in)
{
    uint8_t       out    = 0U;
    const uint8_t *frame = (chip.reading == 1U) ? chip.old :
                           ((chip.reading == 2U) ? taken_frame : chip.out);
    uint16_t      len    = (chip.reading == 1U) ? chip.old_len :
                           ((chip.reading == 2U) ? 6U : chip.out_len);
    uint16_t      index  = (uint16_t)(chip.at - 1U);

    if (chip.at == 0U)
    {
        if (chip.asleep)
        {
            chip.asleep = ((now - chip.selected_at) < (2U * MS)) || (now < chip.ready);
        }

        chip.what   = chip.asleep ? 0U : (in & 0x03U);
        chip.in_len = 0U;
        out         = (uint8_t)chance();
        rule((in == 0x01U) || (in == 0x02U) || (in == 0x03U), "a transfer for nothing");

        chip.reading = (chip.what == 0x03U) ? chip_has() : 0U;
        if (chip.reading != 0U)
        {
            frames++;
        }
        rule((chip.what != 0x03U) || (chip.reading != 0U) || faulty, "a read with nothing there");
    }
    else if (chip.what == 0x01U)
    {
        rule(chip.in_len < FRAME, "a frame without an end");
        if (chip.in_len < FRAME)
        {
            chip.in[chip.in_len++] = in;
        }
    }
    else if (chip.what == 0x02U)
    {
        /* The other bits mean nothing. */
        out = (uint8_t)((chance() & 0x0EU) | ((chip_has() != 0U) ? 1U : 0U));
    }
    else if ((chip.what == 0x03U) && (chip.reading != 0U))
    {
        rule((index < len) || faulty, "a read past the end of a frame");
        out = (index < len) ? frame[index] : 0U;

        if ((frames == flip_frame) && ((flip_bit / 8U) == index))
        {
            out    ^= (uint8_t)(1U << (flip_bit % 8U));
            spoiled = true;
        }
    }
    else
    {
        /* It sleeps. */
    }

    chip.at++;

    return out;
}

/*****************************************************************************************************/
/**
 * @brief Chip select goes low or high.
 */
static void chip_select(bool on)
{
    uint16_t len = (chip.reading == 1U) ? chip.old_len : ((chip.reading == 2U) ? 6U : chip.out_len);

    if (on)
    {
        chip.selected_at = now;
        chip.at          = 0U;
        chip.what        = 0U;
        chip.reading     = 0U;
    }
    else if (chip.what == 0x01U)
    {
        chip_command();
    }
    else if (chip.reading != 0U)
    {
        rule((chip.at >= len) || faulty, "an answer that was not read to its end");

        if (chip.reading == 1U)
        {
            chip.old_len = 0U;
        }
        else if (chip.reading == 2U)
        {
            /* It goes to work when this was read. */
            chip.taken_at = NEVER;
            chip.out_at   = now + chip.delay;
        }
        else
        {
            chip.out_len = 0U;
        }
        chip.reading = 0U;
    }
    else
    {
        /* It was a question. */
    }

    chip.selected = on;
}

/*
 * ****************************************************************************************************
 * The HAL, osal and the asserts, as the library sees them
 * ****************************************************************************************************
*/

void assert_failed(uint8_t *file, uint32_t line)
{
    (void)file;
    (void)line;

    asserts++;

    if (!assert_expected)
    {
        TEST_FAIL_MESSAGE("assert_param failed");
    }

    longjmp(assert_jump, 1);
}

uint32_t HAL_GetTick(void)
{
    now++;
    return (uint32_t)(now / MS);
}

void HAL_Delay(uint32_t Delay)
{
    now += (uint64_t)Delay * MS;
}

void osal_pause(void)
{
    pauses++;

    if (rtos)
    {
        now = ((now / MS) + 1U) * MS;
    }
}

void osal_delay_ms(uint32_t ms)
{
    now += (uint64_t)ms * MS;
}

void HAL_GPIO_WritePin(GPIO_TypeDef *GPIOx, uint16_t GPIO_Pin, GPIO_PinState PinState)
{
    bool on = (PinState == GPIO_PIN_RESET);

    TEST_ASSERT_EQUAL_PTR(&port, GPIOx);
    TEST_ASSERT_EQUAL_UINT16(GPIO_PIN_4, GPIO_Pin);

    /* Only an edge tells the reader that a new transfer begins. */
    rule(!on || !chip.selected, "chip select was low already");

    if (on != chip.selected)
    {
        chip_select(on);
    }
}

static uint8_t turned(uint8_t value)
{
    uint8_t out = value;
    uint8_t i;

    if (hspi.Init.FirstBit == SPI_FIRSTBIT_MSB)
    {
        out = 0U;
        for (i = 0U; i < 8U; i++)
        {
            out |= (uint8_t)(((value >> i) & 1U) << (7U - i));
        }
    }

    return out;
}

HAL_StatusTypeDef HAL_SPI_TransmitReceive(SPI_HandleTypeDef *hspi_, uint8_t *pTxData,
                                          uint8_t *pRxData, uint16_t Size, uint32_t Timeout)
{
    HAL_StatusTypeDef status = HAL_OK;
    uint16_t          i;

    TEST_ASSERT_EQUAL_PTR(&hspi, hspi_);
    TEST_ASSERT_TRUE((Timeout >= 5U) && (Timeout < 100U));

    transfers++;
    rule(chip.selected, "a transfer without chip select");
    rule((Size > 0U) && (Size <= 16U), "a transfer of no length, or a long one");

    /* What the CPU takes around it. */
    now += 2U;

    if (transfers == fail_transfer)
    {
        status = HAL_ERROR;
    }
    else
    {
        for (i = 0U; i < Size; i++)
        {
            /* 5 MHz. */
            now       += (i % 5U) < 3U ? 2U : 1U;
            pRxData[i] = chip.present ? turned(chip_byte(turned(pTxData[i]))) : chip.line;
        }
    }

    return status;
}

/*
 * ****************************************************************************************************
 * Helpers
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Put a card on the reader, with memory that looks like chance and the keys cards come with.
 */
static card_t *put_card(uint8_t slot, pn532_card_t kind, uint8_t uid_len)
{
    static const struct
    {
        uint8_t  sak;
        uint16_t blocks;
        uint8_t  unit;
        uint8_t  size;

    } kinds[] = {
        { 0x10U, 0U, 0U, 0U },   { 0x09U, 20U, 16U, 0U }, { 0x08U, 64U, 16U, 0U },
        { 0x18U, 256U, 16U, 0U }, { 0x00U, 16U, 4U, 0U },  { 0x00U, 45U, 4U, 0x0FU },
        { 0x00U, 135U, 4U, 0x11U }, { 0x00U, 231U, 4U, 0x13U },
        { 0x20U, 0U, 0U, 0U },   { 0x00U, 0U, 0U, 0U },   { 0x00U, 0U, 0U, 0U },
    };
    static const uint8_t trailer[16] = {
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x07U,
        0x80U, 0x69U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
    };
    static const uint8_t version[8] = { 0x00U, 0x04U, 0x04U, 0x02U, 0x01U, 0x00U, 0x00U, 0x03U };

    card_t *card = &cards[slot];
    int    block;
    int    last;
    int    i;

    memset(card, 0, sizeof(*card));
    card->kind    = kind;
    card->uid_len = (kind == PN532_CARD_B) ? 4U : ((kind == PN532_CARD_FELICA) ? 8U : uid_len);
    card->sak     = kinds[kind].sak;
    card->blocks  = kinds[kind].blocks;
    card->unit    = kinds[kind].unit;

    for (i = 0; i < 10; i++)
    {
        card->uid[i] = (uint8_t)chance();
    }

    /* These begin a number that goes on, so no number of one part has them. */
    if (card->uid[0] == 0x88U)
    {
        card->uid[0] = 0x04U;
    }
    if (card->uid[3] == 0x88U)
    {
        card->uid[3] = 0x05U;
    }

    for (block = 0; block < card->blocks; block++)
    {
        for (i = 0; i < 16; i++)
        {
            card->memory[block][i] = (uint8_t)chance();
        }

        if (card->unit == 16U)
        {
            (void)sector_of(block, &last);
            if (block == last)
            {
                memcpy(card->memory[block], trailer, 16U);
            }
        }
    }

    if (kinds[kind].size != 0U)
    {
        memcpy(card->version, version, 8U);
        card->version[6] = kinds[kind].size;
    }

    card->sector      = -1;
    card->no_read     = -1;
    card->no_write    = -1;
    card->locked_from = 0xFF;
    card->says        = 20U;
    card->takes       = 3000U;
    card->present     = true;

    return card;
}

/*****************************************************************************************************/
/**
 * @brief Set the reader up.
 */
static void init_reader(void)
{
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_init(&reader, &hspi, &port, GPIO_PIN_4));
}

/*****************************************************************************************************/
/**
 * @brief Set the reader up, and find the one card on it.
 */
static card_t *find_card(pn532_card_t kind, uint8_t uid_len)
{
    card_t *card = put_card(0U, kind, uid_len);

    init_reader();
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    TEST_ASSERT_EQUAL(kind, reader.data.card);

    return card;
}

/*****************************************************************************************************/
/**
 * @brief The bytes of a card that are the user's, by the test's own count. NULL past the end.
 */
static uint8_t *byte_of(card_t *card, uint16_t address)
{
    uint8_t *byte = NULL;
    int     block;
    int     last;
    int     at    = address;

    if (card->unit == 4U)
    {
        /* Behind them are the lock bytes, the settings and the password. */
        last = (card->kind == PN532_CARD_ULTRALIGHT) ? 16 : (card->blocks - 5);
        if ((4 + (at / 4)) < last)
        {
            byte = &card->memory[4 + (at / 4)][at % 4];
        }
    }
    else
    {
        for (block = 1; (block < card->blocks) && (byte == NULL); block++)
        {
            (void)sector_of(block, &last);
            if (block != last)
            {
                if (at < 16)
                {
                    byte = &card->memory[block][at];
                }
                at -= 16;
            }
        }
    }

    return byte;
}

/*****************************************************************************************************/
/**
 * @brief Check a range against the card, byte by byte.
 */
static void check_range(card_t *card, uint16_t address, const uint8_t *data, uint16_t len)
{
    uint16_t i;

    for (i = 0U; i < len; i++)
    {
        uint8_t *byte = byte_of(card, (uint16_t)(address + i));

        TEST_ASSERT_NOT_NULL(byte);
        TEST_ASSERT_EQUAL_HEX8(*byte, data[i]);
    }
}

/*****************************************************************************************************/
/**
 * @brief Take a card away.
 */
static void take_away(card_t *card)
{
    card->present    = false;
    card->was_halted = false;
    fall_asleep(card);
}

/*****************************************************************************************************/
/**
 * @brief Put a card back.
 */
static void put_back(card_t *card)
{
    card->present = true;
    now          += 10U * MS;
}

/*****************************************************************************************************/
/**
 * @brief Send a command to the card that was found, and check every byte of the answer.
 */
static void check_exchange(card_t *card, uint16_t len, uint16_t says)
{
    static uint8_t command[PN532_EXCHANGE_SIZE];
    static uint8_t answer[PN532_EXCHANGE_SIZE + 1U];
    uint32_t       before = card->commands;
    uint16_t       i;

    for (i = 0U; i < len; i++)
    {
        command[i] = (uint8_t)chance();
    }

    card->says = says;
    memset(answer, 0xA5, sizeof(answer));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_exchange(&reader, command, len, answer, says));
    TEST_ASSERT_EQUAL_UINT16(says, reader.data.answer_len);
    TEST_ASSERT_EQUAL_UINT32(before + 1U, card->commands);

    for (i = 0U; i < says; i++)
    {
        TEST_ASSERT_EQUAL_HEX8(said(command, len, i), answer[i]);
    }
    TEST_ASSERT_EQUAL_HEX8_MESSAGE(0xA5U, answer[says], "wrote past the end");
}

/*****************************************************************************************************/
/**
 * @brief Run a job to its end without waiting in it.
 */
static pn532_err_t run_job(void)
{
    pn532_err_t err;
    uint32_t    waited = pauses;
    uint32_t    passes = 0U;
    uint64_t    start;

    do
    {
        start = now;
        err   = pn532_process(&reader);
        TEST_ASSERT_TRUE_MESSAGE((now - start) < 600U, "process() took long");
        now += 50U;
        passes++;
        TEST_ASSERT_TRUE(passes < 100000U);
    }
    while (err == PN532_ERR_BUSY);

    TEST_ASSERT_EQUAL_UINT32(waited, pauses);
    TEST_ASSERT_TRUE(passes > 1U);
    TEST_ASSERT_EQUAL(err, pn532_process(&reader));

    return err;
}

/*
 * ****************************************************************************************************
 * Unity
 * ****************************************************************************************************
*/

void setUp(void)
{
    memset(&reader, 0xA5, sizeof(reader));
    memset(&chip, 0, sizeof(chip));
    memset(cards, 0, sizeof(cards));

    hspi.Init.CLKPolarity = SPI_POLARITY_LOW;
    hspi.Init.CLKPhase    = SPI_PHASE_1EDGE;
    hspi.Init.DataSize    = SPI_DATASIZE_8BIT;
    hspi.Init.FirstBit    = SPI_FIRSTBIT_MSB;

    now             = 5000U * MS;
    pauses          = 0U;
    transfers       = 0U;
    fail_transfer   = 0U;
    faulty          = false;
    exchanges       = 0U;
    bad_exchange    = 0U;
    bad_count       = 0U;
    bad_other       = 0U;
    odd_len         = 0U;
    bad_status      = 0x02U;
    bad_answer      = false;
    leave_at        = 0U;
    no_through      = 0x02U;
    frames          = 0U;
    flip_frame      = 0U;
    flip_bit        = 0U;
    spoiled         = false;
    noise           = 1U;
    breaks          = 0U;
    broke           = "";
    asserts         = 0U;
    assert_expected = false;

    chip.present = true;
    chip.line    = 0xFFU;
    chip.chip    = 0x32U;
    chip_reset();
    chip.selected = true;
}

void tearDown(void)
{
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0U, breaks, broke);
    TEST_ASSERT_FALSE_MESSAGE(chip.selected, "chip select left low");
}

/*
 * ****************************************************************************************************
 * Tests
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief init wakes the reader, checks it and sets it up.
 */
static void test_init(void)
{
    uint64_t start = now;

    init_reader();
    TEST_ASSERT_TRUE((now - start) < (30U * MS));
    TEST_ASSERT_EQUAL_UINT8(1U, reader.info.version);
    TEST_ASSERT_EQUAL_UINT8(6U, reader.info.revision);
    TEST_ASSERT_EQUAL_UINT8(2U, chip.retries);
    TEST_ASSERT_FALSE(chip.field);
    TEST_ASSERT_EQUAL_UINT8(0U, reader.data.uid_len);
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_process(&reader));

    /* And once more, with the reader awake. */
    init_reader();
}

/*****************************************************************************************************/
/**
 * @brief An SPI set up wrong is refused before any transfer, and so is every call after it.
 */
static void test_init_refuses_a_wrong_spi(void)
{
    static const uint8_t key[6] = { 0 };
    uint8_t              data[16] = { 0 };
    uint8_t              i;

    for (i = 0U; i < 3U; i++)
    {
        hspi.Init.CLKPolarity = (i == 0U) ? SPI_POLARITY_HIGH : SPI_POLARITY_LOW;
        hspi.Init.CLKPhase    = (i == 1U) ? SPI_PHASE_2EDGE : SPI_PHASE_1EDGE;
        hspi.Init.DataSize    = (i == 2U) ? SPI_DATASIZE_4BIT : SPI_DATASIZE_8BIT;

        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_init(&reader, &hspi, &port, GPIO_PIN_4));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_find(&reader));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, 0U, data, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write(&reader, 0U, data, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read_block(&reader, 4U, data));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write_block(&reader, 4U, data));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, data, 1U, data, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_set_key(&reader, PN532_KEY_A, key));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_set_password(&reader, NULL));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_process(&reader));
    }

    TEST_ASSERT_EQUAL_UINT32(0U, transfers);
    chip.selected = false;
}

/*****************************************************************************************************/
/**
 * @brief No reader on the SPI is told, whichever way the line lies, and in good time.
 */
static void test_init_finds_no_reader(void)
{
    static const uint8_t lines[] = { 0xFFU, 0x00U, 0x55U };
    uint64_t             start;
    uint8_t              i;

    chip.present = false;

    for (i = 0U; i < 3U; i++)
    {
        start     = now;
        chip.line = lines[i];
        TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_init(&reader, &hspi, &port, GPIO_PIN_4));
        TEST_ASSERT_TRUE((now - start) > (95U * MS));
        TEST_ASSERT_TRUE((now - start) < (135U * MS));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_find(&reader));
    }
}

/*****************************************************************************************************/
/**
 * @brief Another chip that speaks the same is none.
 */
static void test_init_of_another_chip(void)
{
    chip.chip = 0x31U;
    TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_init(&reader, &hspi, &port, GPIO_PIN_4));
    TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief A reader that takes its time to start is waited for.
 */
static void test_init_waits_for_a_slow_reader(void)
{
    uint64_t start = now;

    chip.ready = now + (70U * MS);
    (void)find_card(PN532_CARD_CLASSIC_1K, 4U);
    TEST_ASSERT_TRUE((now - start) >= (70U * MS));

    /* But not for ever. */
    chip_reset();
    chip.ready = now + (1000U * MS);
    TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_init(&reader, &hspi, &port, GPIO_PIN_4));
}

/*****************************************************************************************************/
/**
 * @brief Every transfer of init may fail, and is told.
 */
static void test_init_reports_a_failed_transfer(void)
{
    uint32_t good;
    uint32_t i;

    /* With an RTOS only, where the reader is asked a fixed number of times. */
    if (rtos)
    {
        init_reader();
        good   = transfers;
        faulty = true;

        for (i = 1U; i <= good; i++)
        {
            transfers     = 0U;
            fail_transfer = i;
            chip_reset();
            TEST_ASSERT_EQUAL(PN532_ERR_SPI, pn532_init(&reader, &hspi, &port, GPIO_PIN_4));
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_find(&reader));
        }

        fail_transfer = 0U;
    }

    init_reader();
}

/*****************************************************************************************************/
/**
 * @brief A card the program before had talked to is found after init.
 */
static void test_init_wakes_what_lies_there(void)
{
    static const pn532_card_t kinds[] = {
        PN532_CARD_CLASSIC_1K, PN532_CARD_NTAG213, PN532_CARD_APDU, PN532_CARD_B,
    };
    uint8_t i;

    for (i = 0U; i < 4U; i++)
    {
        card_t *card = find_card(kinds[i], 4U);

        card->was_halted = true;
        if (i < 2U)
        {
            card->state = CARD_HALT;
        }

        init_reader();
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(kinds[i], reader.data.card);
    }
}

/*****************************************************************************************************/
/**
 * @brief An SPI that sends the lowest bit first by itself works too.
 */
static void test_the_other_bit_order(void)
{
    uint8_t data[40];
    card_t  *card;

    hspi.Init.FirstBit = SPI_FIRSTBIT_LSB;
    card               = find_card(PN532_CARD_NTAG215, 7U);
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 40U));
    check_range(card, 0U, data, 40U);
}

/*****************************************************************************************************/
/**
 * @brief Every kind of card is told, with its number and how much it holds.
 */
static void test_finds_every_kind(void)
{
    static const struct
    {
        pn532_card_t kind;
        uint8_t      uid_len;
        uint16_t     size;

    } cases[] = {
        { PN532_CARD_OTHER, 4U, 0U },          { PN532_CARD_OTHER, 7U, 0U },
        { PN532_CARD_OTHER, 10U, 0U },         { PN532_CARD_MINI, 4U, 224U },
        { PN532_CARD_CLASSIC_1K, 4U, 752U },   { PN532_CARD_CLASSIC_1K, 7U, 752U },
        { PN532_CARD_CLASSIC_4K, 4U, 3440U },  { PN532_CARD_CLASSIC_4K, 7U, 3440U },
        { PN532_CARD_ULTRALIGHT, 7U, 48U },    { PN532_CARD_NTAG213, 7U, 144U },
        { PN532_CARD_NTAG215, 7U, 504U },      { PN532_CARD_NTAG216, 7U, 888U },
        { PN532_CARD_APDU, 4U, 0U },           { PN532_CARD_APDU, 7U, 0U },
        { PN532_CARD_APDU, 10U, 0U },          { PN532_CARD_B, 4U, 0U },
        { PN532_CARD_FELICA, 8U, 0U },
    };
    uint8_t i;
    card_t  *card;

    for (i = 0U; i < (sizeof(cases) / sizeof(cases[0])); i++)
    {
        card = find_card(cases[i].kind, cases[i].uid_len);
        TEST_ASSERT_EQUAL_UINT8(cases[i].uid_len, reader.data.uid_len);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, cases[i].uid_len);
        TEST_ASSERT_EQUAL_HEX8(card->sak, reader.data.sak);
        TEST_ASSERT_EQUAL_UINT16(cases[i].size, reader.data.size);

        /* The last byte is the last. */
        if (cases[i].size != 0U)
        {
            TEST_ASSERT_NOT_NULL(byte_of(card, (uint16_t)(cases[i].size - 1U)));
            TEST_ASSERT_NULL(byte_of(card, cases[i].size));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief The SAK of cards that are not quite one of these.
 */
static void test_tells_a_card_by_its_sak(void)
{
    static const struct
    {
        uint8_t      sak;
        pn532_card_t kind;

    } cases[] = {
        { 0x08U, PN532_CARD_CLASSIC_1K }, { 0x88U, PN532_CARD_CLASSIC_1K },
        { 0x28U, PN532_CARD_APDU },       { 0x19U, PN532_CARD_CLASSIC_1K },
        { 0x18U, PN532_CARD_CLASSIC_4K }, { 0x38U, PN532_CARD_APDU },
        { 0x98U, PN532_CARD_CLASSIC_4K }, { 0x09U, PN532_CARD_MINI },
        { 0x20U, PN532_CARD_APDU },       { 0x10U, PN532_CARD_OTHER },
        { 0x01U, PN532_CARD_OTHER },      { 0x60U, PN532_CARD_APDU },
        { 0x40U, PN532_CARD_OTHER },
    };
    uint8_t i;

    for (i = 0U; i < (sizeof(cases) / sizeof(cases[0])); i++)
    {
        put_card(0U, PN532_CARD_CLASSIC_1K, 4U)->sak = cases[i].sak;
        init_reader();
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(cases[i].kind, reader.data.card);
        TEST_ASSERT_EQUAL_HEX8(cases[i].sak, reader.data.sak);
    }
}

/*****************************************************************************************************/
/**
 * @brief A relative of the NTAG that is none of the three is read as an Ultralight.
 */
static void test_a_relative_is_an_ultralight(void)
{
    static const uint8_t versions[][8] = {
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x0BU, 0x03U }, /* Ultralight EV1. */
        { 0x00U, 0x04U, 0x04U, 0x01U, 0x01U, 0x00U, 0x0BU, 0x03U }, /* NTAG210.        */
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x0FU, 0x03U }, /* No NTAG.        */
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x11U, 0x03U },
        { 0x00U, 0x04U, 0x03U, 0x01U, 0x01U, 0x00U, 0x13U, 0x03U },
    };
    uint8_t i;
    uint8_t data[48];
    card_t  *card;

    for (i = 0U; i < 5U; i++)
    {
        card = put_card(0U, PN532_CARD_ULTRALIGHT, 7U);
        memcpy(card->version, versions[i], 8U);
        init_reader();
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(PN532_CARD_ULTRALIGHT, reader.data.card);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 48U));
        check_range(card, 0U, data, 48U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A card is found once for as long as it lies there, whatever was done with it.
 */
static void test_finds_a_card_once(void)
{
    static const uint8_t wrong[6] = { 1U, 2U, 3U, 4U, 5U, 6U };
    pn532_card_t         kind;
    uint8_t              data[16];
    uint8_t              k;
    uint32_t             sent;
    card_t               *card;

    for (kind = PN532_CARD_OTHER; kind <= PN532_CARD_FELICA; kind++)
    {
        card = find_card(kind, (kind == PN532_CARD_APDU) ? 4U : 7U);

        for (k = 0U; k < 5U; k++)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
        }
        TEST_ASSERT_TRUE(chip.field);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, card->uid_len);

        /* It works after such a look as before it. */
        if (reader.data.size > 0U)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 4U));
        }
        else if (kind >= PN532_CARD_APDU)
        {
            check_exchange(card, 10U, 10U);
        }
        else
        {
            /* There is nothing to be done with it. */
        }
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));

        take_away(card);
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
        TEST_ASSERT_FALSE(chip.field);

        /* It was let go of, so there is none to read, until it is found. */
        put_back(card);
        sent = exchanges;
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_read(&reader, 0U, data, 4U));
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_exchange(&reader, data, 4U, data, 4U));
        TEST_ASSERT_EQUAL_UINT32(sent, exchanges);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(kind, reader.data.card);

        /* Asleep over an error. */
        if (reader.data.size > 0U)
        {
            card->no_read = 5;
            if (kind <= PN532_CARD_CLASSIC_4K)
            {
                (void)pn532_set_key(&reader, PN532_KEY_A, wrong);
            }
            TEST_ASSERT_NOT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, 5U, data));
            TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
            TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief A phone, which has another number each time it is called anew, is found once as well.
 */
static void test_finds_a_phone_once(void)
{
    uint8_t i;
    card_t  *card = put_card(0U, PN532_CARD_APDU, 4U);

    card->phone = true;
    init_reader();
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));

    for (i = 0U; i < 10U; i++)
    {
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
        check_exchange(card, 20U, 20U);

        /* One answer that is lost on the way is no phone that has left. */
        bad_exchange = exchanges + 1U;
        bad_count    = 1U;
        bad_status   = SILENT;
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
        bad_count = 0U;
    }

    take_away(card);
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
    put_back(card);
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, 4U);
}

/*****************************************************************************************************/
/**
 * @brief Another card in place of the one before is found at the first look.
 */
static void test_another_card_in_its_place(void)
{
    pn532_card_t kind;
    pn532_card_t other;
    uint8_t      data[16];
    card_t       *first;
    card_t       *second;

    for (kind = PN532_CARD_OTHER; kind <= PN532_CARD_FELICA; kind++)
    {
        for (other = PN532_CARD_CLASSIC_1K; other <= PN532_CARD_FELICA; other++)
        {
            first = find_card(kind, 7U);
            if (reader.data.size > 0U)
            {
                TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
            }

            take_away(first);
            second = put_card(1U, other, 7U);
            now   += 10U * MS;

            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
            TEST_ASSERT_EQUAL(other, reader.data.card);
            TEST_ASSERT_EQUAL_UINT8(second->uid_len, reader.data.uid_len);
            TEST_ASSERT_EQUAL_HEX8_ARRAY(second->uid, reader.data.uid, second->uid_len);

            /* The sector that was open on the first is not on this one. */
            if (reader.data.size > 0U)
            {
                TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
                check_range(second, 0U, data, 16U);
            }
            take_away(second);
            TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Of cards that lie there together the next is found when the one before was taken away.
 */
static void test_cards_at_once(void)
{
    static const pn532_card_t kinds[CARDS] = {
        PN532_CARD_NTAG213, PN532_CARD_CLASSIC_1K, PN532_CARD_B, PN532_CARD_FELICA,
    };
    uint8_t i;
    uint8_t data[16];

    for (i = 0U; i < CARDS; i++)
    {
        (void)put_card(i, kinds[i], (i == 1U) ? 4U : 7U);
    }
    init_reader();

    for (i = 0U; i < CARDS; i++)
    {
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(kinds[i], reader.data.card);
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));

        if (i < 2U)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
            check_range(&cards[i], 0U, data, 16U);
        }
        take_away(&cards[i]);
    }

    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief What the reader says of a card that no card says is no card.
 */
static void test_a_card_that_is_none(void)
{
    static const uint8_t lens[] = { 0U, 1U, 5U, 8U, 9U, 11U, 200U, 255U };
    uint8_t              i;

    for (i = 0U; i < sizeof(lens); i++)
    {
        put_card(0U, PN532_CARD_OTHER, 4U)->uid_len = 4U;
        init_reader();
        cards[0].uid_len = lens[i];

        /* Past the end of what the model has is zeros in it. */
        if (lens[i] <= 10U)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
            TEST_ASSERT_EQUAL_UINT8(0U, reader.data.uid_len);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief The whole of every card, read at once and in pieces of every size.
 */
static void test_reads_every_byte(void)
{
    static uint8_t data[3440];
    pn532_card_t   kind;
    card_t         *card;
    uint16_t       size;
    uint16_t       address;
    uint16_t       len;
    uint16_t       i;

    for (kind = PN532_CARD_MINI; kind <= PN532_CARD_NTAG216; kind++)
    {
        card = find_card(kind, 7U);
        size = reader.data.size;

        memset(data, 0, sizeof(data));
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, size));
        check_range(card, 0U, data, size);

        for (i = 0U; i < 60U; i++)
        {
            address = (uint16_t)(chance() % size);
            len     = (uint16_t)(1U + (chance() % 70U));
            len     = (len > (size - address)) ? (uint16_t)(size - address) : len;

            memset(data, 0xA5, sizeof(data));
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, address, data, len));
            check_range(card, address, data, len);
            TEST_ASSERT_EQUAL_HEX8_MESSAGE(0xA5U, data[len], "wrote past the end");
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Writes of every size change their bytes and no other, wherever they begin.
 */
static void test_writes_only_what_is_meant(void)
{
    static card_t  before;
    static uint8_t data[3440];
    pn532_card_t   kind;
    card_t         *card;
    uint16_t       size;
    uint16_t       address;
    uint16_t       len;
    uint16_t       i;
    uint16_t       k;

    for (kind = PN532_CARD_MINI; kind <= PN532_CARD_NTAG216; kind++)
    {
        card = find_card(kind, 7U);
        size = reader.data.size;

        for (i = 0U; i < 60U; i++)
        {
            address = (i == 0U) ? 0U : (uint16_t)(chance() % size);
            len     = (i == 0U) ? size : (uint16_t)(1U + (chance() % 70U));
            len     = (len > (size - address)) ? (uint16_t)(size - address) : len;

            for (k = 0U; k < len; k++)
            {
                data[k] = (uint8_t)chance();
            }

            before = *card;
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write(&reader, address, data, len));
            check_range(card, address, data, len);

            for (k = 0U; k < len; k++)
            {
                *byte_of(&before, (uint16_t)(address + k)) = data[k];
            }
            TEST_ASSERT_EQUAL_MEMORY(before.memory, card->memory, sizeof(before.memory));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Ranges past the end, and none at all, are refused with no word to the card.
 */
static void test_refuses_what_is_not_there(void)
{
    pn532_card_t kind;
    uint8_t      data[16] = { 0 };
    uint32_t     sent;
    uint16_t     size;

    for (kind = PN532_CARD_OTHER; kind <= PN532_CARD_FELICA; kind++)
    {
        (void)find_card(kind, 7U);
        size = reader.data.size;
        sent = exchanges;

        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, 0U, data, 0U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, size, data, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, 0U, data, size + 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, 0xFFFFU, data, 2U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, 2U, data, 0xFFFFU));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write(&reader, 0U, data, 0U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write(&reader, size, data, 1U));

        if (kind <= PN532_CARD_CLASSIC_1K)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID,
                              pn532_read_block(&reader, (uint8_t)cards[0].blocks, data));
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID,
                              pn532_write_block(&reader, (uint8_t)cards[0].blocks, data));
        }

        TEST_ASSERT_EQUAL_UINT32(sent, exchanges);

        /* It was no error of the card's, and is no end to it. */
        if (size != 0U)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, size - 1U, data, 1U));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Before a card was found there is none to read.
 */
static void test_no_card_to_read(void)
{
    uint8_t data[16];

    init_reader();
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_read(&reader, 0U, data, 1U));
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_write(&reader, 0U, data, 1U));
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_read_block(&reader, 4U, data));
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
}

/*****************************************************************************************************/
/**
 * @brief Blocks by their own number, with the maker's and the ones with the keys.
 */
static void test_blocks_by_number(void)
{
    pn532_card_t kind;
    card_t       *card;
    uint8_t      data[17];
    uint8_t      bytes[16];
    uint16_t     block;
    int          trailer = -1;
    uint8_t      i;

    for (kind = PN532_CARD_MINI; kind <= PN532_CARD_NTAG216; kind++)
    {
        card = find_card(kind, 7U);

        for (block = 0U; block < card->blocks; block++)
        {
            memset(data, 0xA5, sizeof(data));
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, (uint8_t)block, data));
            TEST_ASSERT_EQUAL_HEX8(0xA5U, data[card->unit]);

            if (card->unit == 16U)
            {
                (void)sector_of(block, &trailer);
            }

            /* The card does not give key A away. */
            i = ((int)block == trailer) ? 6U : 0U;
            TEST_ASSERT_EQUAL_HEX8_ARRAY(&card->memory[block][i], &data[i], card->unit - i);

            for (i = 0U; i < 16U; i++)
            {
                bytes[i] = (uint8_t)chance();
            }

            if ((block >= 2U) && ((int)block != trailer))
            {
                TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write_block(&reader, (uint8_t)block, bytes));
                TEST_ASSERT_EQUAL_HEX8_ARRAY(bytes, card->memory[block], card->unit);
            }
        }

        TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_write_block(&reader, 0U, bytes));
    }
}

/*****************************************************************************************************/
/**
 * @brief Keys that were changed are the ones that open, and access bits that would lock for ever
 *        are not written.
 */
static void test_changes_the_keys(void)
{
    uint8_t  trailer[16] = {
        0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U, 0xA6U, 0xFFU, 0x07U,
        0x80U, 0x69U, 0xB1U, 0xB2U, 0xB3U, 0xB4U, 0xB5U, 0xB6U,
    };
    uint8_t  bad[16];
    uint8_t  data[16];
    uint8_t  bit;
    uint32_t sent;
    card_t   *card = find_card(PN532_CARD_CLASSIC_4K, 4U);

    /* Each of the 24 bits by itself. */
    sent = exchanges;
    for (bit = 0U; bit < 24U; bit++)
    {
        memcpy(bad, trailer, 16U);
        bad[6U + (bit / 8U)] ^= (uint8_t)(1U << (bit % 8U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write_block(&reader, 7U, bad));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write_block(&reader, 143U, bad));
    }
    TEST_ASSERT_EQUAL_UINT32(sent, exchanges);

    /* A block with data may have anything there. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write_block(&reader, 6U, bad));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write_block(&reader, 131U, bad));

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write_block(&reader, 7U, trailer));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write_block(&reader, 143U, trailer));

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, 8U, data));
    TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read_block(&reader, 4U, data));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, trailer));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, 4U, data));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[4], data, 16U);
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_B, &trailer[10]));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, 142U, data));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[142], data, 16U);
}

/*****************************************************************************************************/
/**
 * @brief A wrong key is told from a card that is gone, and the right one opens after it.
 */
static void test_a_wrong_key(void)
{
    static const uint8_t wrong[6] = { 1U, 2U, 3U, 4U, 5U, 6U };
    uint8_t              right[6];
    uint8_t              data[16];
    uint8_t              uid_len;
    card_t               *card;

    memset(right, 0xFF, sizeof(right));

    for (uid_len = 4U; uid_len <= 7U; uid_len += 3U)
    {
        card = find_card(PN532_CARD_CLASSIC_1K, uid_len);

        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, wrong));
        TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 100U, data, 16U));
        TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_write(&reader, 100U, data, 16U));

        /* Each was tried twice. */
        TEST_ASSERT_EQUAL_UINT32(4U, card->wrong);

        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, right));
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 100U, data, 16U));
        check_range(card, 100U, data, 16U);

        /* Wrong for a sector after one that is open. */
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, wrong));
        TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 300U, data, 16U));
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, right));
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 300U, data, 16U));

        take_away(card);
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_read(&reader, 0U, data, 16U));
    }

    TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_set_key(&reader, (pn532_key_t)0x62, right));
    TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_set_key(&reader, (pn532_key_t)0, right));
}

/*****************************************************************************************************/
/**
 * @brief A sector is opened once for as long as it is read.
 */
static void test_opens_a_sector_once(void)
{
    uint8_t  data[96];
    uint32_t i;
    uint32_t sent;
    uint32_t opened;
    uint8_t  first;
    uint8_t  second;
    card_t   *card = find_card(PN532_CARD_CLASSIC_1K, 4U);

    for (i = 0U; i < 5U; i++)
    {
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 32U, data, 48U));
        check_range(card, 32U, data, 48U);
    }
    TEST_ASSERT_EQUAL_UINT32(1U, card->opened);

    /* 80 to 175 is in sectors 2 and 3. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 80U, data, 96U));
    check_range(card, 80U, data, 96U);
    TEST_ASSERT_EQUAL_UINT32(3U, card->opened);

    /* What is open does not stay so for another key. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, data));
    TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 160U, data, 16U));

    /* From each sector of the largest to each other, one key and one block. */
    card = find_card(PN532_CARD_CLASSIC_4K, 4U);
    for (i = 0U; i < (40U * 40U); i++)
    {
        first  = (uint8_t)(i / 40U);
        second = (uint8_t)(i % 40U);
        first  = (first < 32U) ? (uint8_t)(4U * first) : (uint8_t)(128U + (16U * (first - 32U)));
        second = (second < 32U) ? (uint8_t)((4U * second) + 1U) :
                                  (uint8_t)(128U + (16U * (second - 32U)) + 9U);

        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, first, data));
        opened = card->opened;
        sent   = exchanges;
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, second, data));
        TEST_ASSERT_EQUAL_UINT32(opened + (((i / 40U) != (i % 40U)) ? 1U : 0U), card->opened);
        TEST_ASSERT_EQUAL_UINT32(sent + 1U + (card->opened - opened), exchanges);
        TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[second], data, 16U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A password on one kind of NTAG.
 */
static void password_of(pn532_card_t kind)
{
    static const uint8_t right[4] = { 0xDEU, 0xADU, 0xBEU, 0xEFU };
    static const uint8_t wrong[4] = { 1U, 2U, 3U, 4U };
    uint8_t              data[64];
    uint32_t             sent;
    card_t               *card = find_card(kind, 7U);

    memcpy(card->password, right, 4U);
    card->locked_from  = 20;
    card->locked_reads = true;

    /* Page 20 is byte 64. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 64U));
    check_range(card, 0U, data, 64U);
    TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_read(&reader, 56U, data, 16U));
    TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_write(&reader, 64U, data, 4U));

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_password(&reader, wrong));
    TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 64U, data, 16U));
    TEST_ASSERT_EQUAL_UINT32(1U, card->wrong);

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_password(&reader, right));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 64U, data, 64U));
    check_range(card, 64U, data, 64U);
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write(&reader, 65U, data, 9U));
    check_range(card, 65U, data, 9U);

    sent = exchanges;
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 64U, data, 16U));
    TEST_ASSERT_EQUAL_UINT32(sent + 1U, exchanges);

    /* Another one is given to the card, though it is open. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_password(&reader, wrong));
    TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 64U, data, 16U));
    TEST_ASSERT_EQUAL_UINT32(2U, card->wrong);

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_password(&reader, NULL));
    take_away(card);
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_read(&reader, 0U, data, 4U));
    put_back(card);
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_read(&reader, 64U, data, 4U));
    TEST_ASSERT_EQUAL_UINT32(2U, card->wrong);
}

/*****************************************************************************************************/
/**
 * @brief The password of an NTAG opens what is behind it, and is given once.
 */
static void test_a_password(void)
{
    password_of(PN532_CARD_NTAG213);
    password_of(PN532_CARD_NTAG215);
    password_of(PN532_CARD_NTAG216);
}

/*****************************************************************************************************/
/**
 * @brief A password is for NTAG cards alone.
 */
static void test_a_password_and_other_cards(void)
{
    static const uint8_t password[4] = { 1U, 2U, 3U, 4U };
    pn532_card_t         kind;
    uint8_t              data[48];
    card_t               *card;

    for (kind = PN532_CARD_MINI; kind <= PN532_CARD_ULTRALIGHT; kind++)
    {
        card = find_card(kind, 7U);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_password(&reader, password));
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 48U));
        check_range(card, 0U, data, 48U);
    }
}

/*****************************************************************************************************/
/**
 * @brief What the card refuses is told, whatever the reader makes of it, and the next call works.
 */
static void test_a_refusal(void)
{
    static const uint8_t noes[] = { 0x01U, 0x02U, 0x04U, 0x05U, 0x13U };
    static card_t        before;
    pn532_card_t         kind;
    card_t               *card;
    uint16_t             address;
    uint8_t              data[48];
    uint8_t              i;

    for (i = 0U; i < sizeof(noes); i++)
    {
        no_through = noes[i];

        for (kind = PN532_CARD_MINI; kind <= PN532_CARD_NTAG216; kind++)
        {
            card           = find_card(kind, 7U);
            card->no_read  = 6;
            card->no_write = 5;

            TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_read_block(&reader, 6U, data));
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_block(&reader, 5U, data));
            TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[5], data, card->unit);
            TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_write_block(&reader, 5U, data));
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write_block(&reader, 6U, data));
            TEST_ASSERT_EQUAL_HEX8_ARRAY(data, card->memory[6], card->unit);

            /* All up to there is read, and no more. */
            if (kind > PN532_CARD_CLASSIC_4K)
            {
                memset(data, 0xA5, sizeof(data));
                TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_read(&reader, 0U, data, 16U));
                check_range(card, 0U, data, 8U);
                TEST_ASSERT_EQUAL_HEX8(0xA5U, data[8]);
            }

            /* A write of 2 bytes, refused after the rest of the block was read. The next one
               is about another block, and has to read that. */
            card->no_read = -1;
            address       = (card->unit == 16U) ? 50U : 6U;
            TEST_ASSERT_EQUAL(PN532_ERR_REFUSED, pn532_write(&reader, address, data, 2U));
            before = *card;
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write(&reader, 1U, data, 2U));
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
            check_range(&before, 0U, data, 1U);
            check_range(card, 0U, data, 16U);
            TEST_ASSERT_EQUAL_HEX8(*byte_of(&before, 3U), *byte_of(card, 3U));
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief After a second try has worked the pages come several at once again.
 */
static void test_goes_back_to_several_pages(void)
{
    uint8_t  data[160];
    uint32_t sent;
    card_t   *card = find_card(PN532_CARD_NTAG215, 7U);

    sent = exchanges;
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 160U));
    TEST_ASSERT_EQUAL_UINT32(sent + 10U, exchanges);

    /* One goes wrong: the card is called again, and one page comes by itself. */
    sent         = exchanges;
    bad_exchange = exchanges + 2U;
    bad_count    = 1U;
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 160U));
    TEST_ASSERT_TRUE(spoiled);
    check_range(card, 0U, data, 160U);
    TEST_ASSERT_EQUAL_UINT32(sent + 13U, exchanges);
}

/*****************************************************************************************************/
/**
 * @brief A read and a write whose every step may go wrong. Returns what the last of them said.
 */
static pn532_err_t find_read_write(uint8_t *data)
{
    pn532_err_t err = pn532_find(&reader);

    if (err == PN532_ERR_NONE)
    {
        err = pn532_read(&reader, 5U, data, 40U);
    }

    if (err == PN532_ERR_NONE)
    {
        err = pn532_write(&reader, 3U, data, 30U);
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Whatever is lost on the air once is made good by a second try.
 */
static void test_a_lost_bit(void)
{
    static const pn532_card_t kinds[]    = {
        PN532_CARD_CLASSIC_1K, PN532_CARD_ULTRALIGHT, PN532_CARD_NTAG215,
    };
    static const uint8_t      statuses[] = { 0x01U, 0x02U, 0x05U, 0x13U, 0x14U };
    static card_t             before;
    uint8_t                   data[40];
    uint8_t                   i;
    uint8_t                   k;
    uint32_t                  at;
    uint32_t                  hit;
    card_t                    *card;

    for (i = 0U; i < 3U; i++)
    {
        for (k = 0U; k < (2U * sizeof(statuses)); k++)
        {
            bad_status = statuses[k / 2U];
            bad_answer = ((k % 2U) != 0U);
            hit        = 0U;

            /* Each word to the card, the second to the last. */
            exchanges = 2U;
            for (at = 2U; at <= exchanges; at++)
            {
                card         = put_card(0U, kinds[i], 7U);
                before       = *card;
                exchanges    = 0U;
                bad_exchange = at;
                bad_count    = 1U;
                spoiled      = false;
                init_reader();

                TEST_ASSERT_EQUAL(PN532_ERR_NONE, find_read_write(data));
                bad_count = 0U;
                hit      += spoiled ? 1U : 0U;
                TEST_ASSERT_EQUAL(kinds[i], reader.data.card);
                check_range(&before, 5U, data, 40U);
                check_range(card, 3U, data, 30U);
                TEST_ASSERT_EQUAL_HEX8(*byte_of(&before, 2U), *byte_of(card, 2U));
                TEST_ASSERT_EQUAL_HEX8(*byte_of(&before, 33U), *byte_of(card, 33U));
                TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
            }

            TEST_ASSERT_TRUE(hit >= 8U);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief What goes wrong twice is told for what it is, and the card can be read after it.
 */
static void test_lost_twice(void)
{
    static const struct
    {
        uint8_t     status;
        pn532_err_t err;

    } cases[] = {
        { 0x01U, PN532_ERR_REFUSED }, { 0x02U, PN532_ERR_CARD },    { 0x03U, PN532_ERR_CARD },
        { 0x05U, PN532_ERR_CARD },    { 0x13U, PN532_ERR_REFUSED }, { 0x14U, PN532_ERR_REFUSED },
        { 0x3FU, PN532_ERR_CARD },
    };
    static const pn532_card_t kinds[] = { PN532_CARD_CLASSIC_1K, PN532_CARD_NTAG213 };
    uint8_t                   data[16];
    uint8_t                   i;
    uint8_t                   k;
    card_t                    *card;

    for (i = 0U; i < 2U; i++)
    {
        for (k = 0U; k < (sizeof(cases) / sizeof(cases[0])); k++)
        {
            card = find_card(kinds[i], 4U);
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));

            /* The card is called in between, which is no exchange with it. */
            bad_status   = cases[k].status;
            bad_exchange = exchanges + 1U;
            bad_count    = 3U;
            TEST_ASSERT_EQUAL((i == 0U) ? PN532_ERR_KEY : cases[k].err,
                              pn532_read(&reader, 0U, data, 16U));
            bad_count = 0U;
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write(&reader, 0U, data, 16U));

            bad_exchange = exchanges + 1U;
            bad_count    = 3U;
            TEST_ASSERT_EQUAL((i == 0U) ? PN532_ERR_KEY : cases[k].err,
                              pn532_write(&reader, 0U, data, 16U));
            bad_count = 0U;
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
            check_range(card, 0U, data, 16U);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief Two losses in one call, each of another block, are each made good.
 */
static void test_lost_here_and_there(void)
{
    static const pn532_card_t kinds[] = {
        PN532_CARD_CLASSIC_1K, PN532_CARD_ULTRALIGHT, PN532_CARD_NTAG215,
    };
    uint8_t data[48];
    uint8_t i;
    card_t  *card;

    for (i = 0U; i < 3U; i++)
    {
        card = find_card(kinds[i], 7U);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 48U));

        /* The first word, and one after the card was called again. */
        bad_exchange = exchanges + 1U;
        bad_count    = 1U;
        bad_other    = exchanges + 5U;
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_write(&reader, 0U, data, 48U));
        TEST_ASSERT_TRUE(exchanges > bad_other);
        check_range(card, 0U, data, 48U);

        bad_exchange = exchanges + 1U;
        bad_other    = exchanges + 5U;
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 48U));
        check_range(card, 0U, data, 48U);
        bad_count = 0U;
        bad_other = 0U;
    }
}

/*****************************************************************************************************/
/**
 * @brief An answer that is shorter or longer than it should be is never taken for good.
 */
static void test_an_answer_of_another_length(void)
{
    static const uint8_t lens[] = { 1U, 4U, 7U, 9U, 12U, 20U };
    uint8_t              data[16];
    uint8_t              i;

    for (i = 0U; i < sizeof(lens); i++)
    {
        /* What the card says it is, so it is taken for the least it can be. */
        (void)put_card(0U, PN532_CARD_NTAG213, 7U);
        init_reader();
        odd_len = lens[i];
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(PN532_CARD_ULTRALIGHT, reader.data.card);
        odd_len = 0U;

        /* Its pages, which are read one by one then, and its yes to a password. */
        (void)find_card(PN532_CARD_NTAG213, 7U);
        odd_len = lens[i];
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
        check_range(&cards[0], 0U, data, 16U);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_password(&reader, cards[0].password));
        TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 0U, data, 16U));
        odd_len = 0U;
    }
}

/*****************************************************************************************************/
/**
 * @brief Another card that takes the place of the one that is read is not read for it.
 */
static void test_another_card_during_a_read(void)
{
    static const uint8_t wrong[6] = { 1U, 2U, 3U, 4U, 5U, 6U };
    uint8_t              data[16];
    card_t               *card = find_card(PN532_CARD_CLASSIC_1K, 4U);

    /* Asleep over a wrong key, so it is called by its number first. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_set_key(&reader, PN532_KEY_A, wrong));
    TEST_ASSERT_EQUAL(PN532_ERR_KEY, pn532_read(&reader, 0U, data, 16U));
    take_away(card);
    card = put_card(1U, PN532_CARD_NTAG213, 7U);
    now += 10U * MS;

    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_read(&reader, 0U, data, 16U));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, 7U);
}

/*****************************************************************************************************/
/**
 * @brief Commands and answers of every length, on each kind of card that takes them.
 */
static void test_exchange(void)
{
    pn532_card_t kind;
    uint16_t     len;
    card_t       *card;

    for (kind = PN532_CARD_APDU; kind <= PN532_CARD_FELICA; kind++)
    {
        card = find_card(kind, 7U);

        for (len = 1U; len <= PN532_EXCHANGE_SIZE; len++)
        {
            check_exchange(card, len, (uint16_t)(1U + (chance() % PN532_EXCHANGE_SIZE)));
            check_exchange(card, (uint16_t)(1U + (chance() % PN532_EXCHANGE_SIZE)), len);
        }

        check_exchange(card, 5U, 0U);

        /* A bank card may think for seconds. */
        card->takes = 9000U * MS;
        check_exchange(card, 5U, 5U);
    }
}

/*****************************************************************************************************/
/**
 * @brief Commands that cannot be are refused with no word to the card, and do it no harm.
 */
static void test_exchange_refuses(void)
{
    static uint8_t data[300];
    pn532_card_t   kind;
    uint32_t       sent;
    card_t         *card;

    init_reader();
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_exchange(&reader, data, 4U, data, 4U));

    for (kind = PN532_CARD_OTHER; kind <= PN532_CARD_FELICA; kind++)
    {
        card = find_card(kind, 7U);
        sent = exchanges;
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, data, 0U, data, 4U));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, data, 263U, data, 4U));
        TEST_ASSERT_EQUAL_UINT32(sent, exchanges);

        if (kind < PN532_CARD_APDU)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, data, 4U, data, 4U));
            TEST_ASSERT_EQUAL_UINT32(sent, exchanges);
        }
        else
        {
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read(&reader, 0U, data, 1U));
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write(&reader, 0U, data, 1U));
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_read_block(&reader, 0U, data));
            TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_write_block(&reader, 0U, data));
            TEST_ASSERT_EQUAL_UINT32(sent, exchanges);
            check_exchange(card, 10U, 10U);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief An exchange that did not go well is told, and the next look finds the card anew.
 */
static void test_exchange_goes_wrong(void)
{
    static const struct
    {
        uint8_t     status;
        pn532_err_t err;

    } cases[] = {
        { 0x01U, PN532_ERR_NO_CARD }, { 0x2BU, PN532_ERR_NO_CARD }, { 0x02U, PN532_ERR_CARD },
        { 0x0BU, PN532_ERR_CARD },    { 0x13U, PN532_ERR_CARD },
    };
    uint8_t      data[20] = { 0 };
    pn532_card_t kind;
    uint8_t      i;
    card_t       *card;

    for (kind = PN532_CARD_APDU; kind <= PN532_CARD_FELICA; kind++)
    {
        for (i = 0U; i < 5U; i++)
        {
            card         = find_card(kind, 4U);
            card->phone  = (kind == PN532_CARD_APDU) && ((i % 2U) != 0U);
            check_exchange(card, 20U, 20U);
            bad_status   = cases[i].status;
            bad_exchange = exchanges + 1U;
            bad_count    = 1U;
            TEST_ASSERT_EQUAL(cases[i].err, pn532_exchange(&reader, data, 20U, data, 20U));
            TEST_ASSERT_EQUAL_UINT16(0U, reader.data.answer_len);
            bad_count = 0U;

            TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_exchange(&reader, data, 20U, data, 20U));
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
            check_exchange(card, 20U, 20U);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief An answer that is longer than there is room is told, and not written past the end.
 */
static void test_an_answer_too_long(void)
{
    uint8_t command[20] = { 0 };
    uint8_t answer[24];
    card_t  *card = find_card(PN532_CARD_APDU, 7U);

    memset(answer, 0xA5, sizeof(answer));
    card->says = 21U;
    TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, command, 20U, answer, 20U));
    TEST_ASSERT_EQUAL_UINT16(21U, reader.data.answer_len);
    TEST_ASSERT_EQUAL_HEX8(said(command, 20U, 19U), answer[19]);
    TEST_ASSERT_EQUAL_HEX8(0xA5U, answer[20]);

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, command, 20U, answer, 0U));

    /* More than the reader itself can hold. */
    {
        static uint8_t all[300];

        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
        card->says = 263U;
        memset(all, 0xA5, sizeof(all));
        TEST_ASSERT_EQUAL(PN532_ERR_INVALID, pn532_exchange(&reader, command, 20U, all, 300U));
        TEST_ASSERT_EQUAL_HEX8(0xA5U, all[262]);
    }

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    check_exchange(card, 20U, 20U);
}

/*****************************************************************************************************/
/**
 * @brief A bit that is wrong on the wires, in any place of any frame, is never taken for good.
 */
static void test_every_bit_on_the_wires(void)
{
    static const pn532_card_t kinds[] = { PN532_CARD_NTAG213, PN532_CARD_APDU };
    uint8_t                   data[16];
    uint8_t                   i;
    uint32_t                  from;
    uint32_t                  at;
    uint16_t                  bit;
    bool                      done;
    pn532_err_t               err;
    card_t                    *card;

    faulty = true;

    for (i = 0U; i < 2U; i++)
    {
        for (at = 1U; at <= 6U; at++)
        {
            done = false;

            /* Bare metal not each of them, as it asks a reader that is silent without end. */
            for (bit = 0U; !done; bit = (uint16_t)(bit + (rtos ? 1U : 13U)))
            {
                card = put_card(0U, kinds[i], 7U);
                init_reader();
                from       = frames;
                spoiled    = false;
                flip_frame = from + at;
                flip_bit   = bit;

                err = pn532_find(&reader);
                if ((err == PN532_ERR_NONE) && (i == 0U))
                {
                    err = pn532_read(&reader, 0U, data, 16U);
                }
                if ((err == PN532_ERR_NONE) && (i == 1U))
                {
                    card->says = 16U;
                    err        = pn532_exchange(&reader, data, 16U, data, 16U);
                }

                if (!spoiled)
                {
                    /* That was the end of the frame, or of all of them. */
                    TEST_ASSERT_EQUAL(PN532_ERR_NONE, err);
                    TEST_ASSERT_TRUE((bit >= 48U) || ((i == 1U) && (at > 4U)));
                    done = true;
                }
                else if (err == PN532_ERR_NONE)
                {
                    /* The last byte, which is a 0 for nobody, and of what says that the reader
                       has taken a command. */
                    TEST_ASSERT_TRUE(((at % 2U) == 1U) ? (bit >= 40U) : (bit >= 80U));
                }
                else
                {
                    TEST_ASSERT_TRUE((err == PN532_ERR_NO_DEVICE) || (err == PN532_ERR_TIMEOUT));
                }

                flip_frame = 0U;

                /* It is found again, unless it was found and is still known. */
                if (reader.priv.link == 0U)
                {
                    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
                }
                TEST_ASSERT_EQUAL(kinds[i], reader.data.card);
                TEST_ASSERT_EQUAL_HEX8_ARRAY(card->uid, reader.data.uid, 7U);

                if (i == 0U)
                {
                    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
                    check_range(card, 0U, data, 16U);
                }
                else
                {
                    check_exchange(card, 10U, 10U);
                }
            }
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief An answer to a command from before is no answer to this one.
 */
static void test_an_old_answer(void)
{
    uint8_t  old[1] = { 0U };
    uint8_t  data[16];
    uint8_t  code;
    card_t   *card  = find_card(PN532_CARD_CLASSIC_1K, 4U);

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));

    for (code = 0x41U; code <= 0x4BU; code += 0x02U)
    {
        /* Before the reader says that it has taken the command, any. */
        chip.old_len = chip_frame(chip.old, code, old, 1U);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
        check_range(card, 0U, data, 16U);

        /* And after it, one of another command. */
        if (code != 0x41U)
        {
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_nb(&reader, 0U, data, 16U));
            while (chip.taken_at != NEVER)
            {
                now += 50U;
                TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_process(&reader));
            }
            chip.old_len = chip_frame(chip.old, code, old, 1U);
            while (pn532_process(&reader) == PN532_ERR_BUSY)
            {
                now += 50U;
            }
            TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_process(&reader));
            check_range(card, 0U, data, 16U);
        }
    }
}

/*****************************************************************************************************/
/**
 * @brief A frame that says that the reader did not understand is an error, and so is one of a
 *        length that cannot be.
 */
static void test_frames_that_cannot_be(void)
{
    static const uint8_t refusal[8]  = { 0x00U, 0x00U, 0xFFU, 0x01U, 0xFFU, 0x7FU, 0x81U, 0x00U };
    static const uint8_t empty[8]    = { 0x00U, 0x00U, 0xFFU, 0x01U, 0xFFU, 0xD5U, 0x2BU, 0x00U };
    static const uint8_t too_long[]  = { 0x00U, 0x00U, 0xFFU, 0xFFU, 0xFFU, 0x01U, 0x0AU, 0xF5U,
                                         0xD5U, 0x4BU, 0x00U };
    static const uint8_t short_list[9] = { 1U, 1U, 0x00U, 0x04U, 0x08U, 4U, 0xAAU, 0xBBU, 0xCCU };
    static const struct
    {
        const uint8_t *frame;
        uint16_t      len;

    } cases[] = {
        { refusal, sizeof(refusal) }, { empty, sizeof(empty) }, { too_long, sizeof(too_long) },
    };
    uint8_t i;

    faulty = true;

    for (i = 0U; i < 3U; i++)
    {
        (void)put_card(0U, PN532_CARD_CLASSIC_1K, 4U);
        init_reader();
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find_nb(&reader));
        while (chip.taken_at != NEVER)
        {
            now += 50U;
            TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_process(&reader));
        }
        memset(chip.out, 0, sizeof(chip.out));
        memcpy(chip.out, cases[i].frame, cases[i].len);
        now += 100U * MS;
        TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_process(&reader));
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
    }

    /* A card whose number is not all there is none. */
    (void)put_card(0U, PN532_CARD_CLASSIC_1K, 4U);
    init_reader();
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find_nb(&reader));
    while (chip.taken_at != NEVER)
    {
        now += 50U;
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_process(&reader));
    }
    chip.out_len = chip_frame(chip.out, 0x4BU, short_list, sizeof(short_list));
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, run_job());
}

/*****************************************************************************************************/
/**
 * @brief A transfer that fails, at any place: told, and the next try works.
 */
static void test_a_failed_transfer(void)
{
    static const pn532_card_t kinds[] = {
        PN532_CARD_CLASSIC_1K, PN532_CARD_NTAG215, PN532_CARD_APDU,
    };
    uint8_t                   data[40];
    uint8_t                   i;
    uint32_t                  at;
    bool                      done;
    pn532_err_t               err;

    init_reader();
    faulty = true;

    /* Bare metal asks the reader too often to count. */
    for (i = 0U; rtos && (i < 3U); i++)
    {
        done = false;

        for (at = 1U; !done; at++)
        {
            (void)put_card(0U, kinds[i], 7U);
            init_reader();
            transfers     = 0U;
            fail_transfer = at;

            err = (i < 2U) ? find_read_write(data) : pn532_find(&reader);
            if ((err == PN532_ERR_NONE) && (i == 2U))
            {
                err = pn532_exchange(&reader, data, 20U, data, 20U);
            }

            if (err == PN532_ERR_NONE)
            {
                TEST_ASSERT_TRUE(transfers < at);
                done = true;
            }
            else
            {
                TEST_ASSERT_EQUAL_UINT32(at, transfers);
                TEST_ASSERT_EQUAL(PN532_ERR_SPI, pn532_process(&reader));

                /* A card that was not told of is new, and one that took commands is too. */
                if ((reader.priv.link == 0U) || (i == 2U))
                {
                    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
                }
                TEST_ASSERT_EQUAL(kinds[i], reader.data.card);

                if (i < 2U)
                {
                    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 5U, data, 40U));
                    check_range(&cards[0], 5U, data, 40U);
                }
                else
                {
                    check_exchange(&cards[0], 10U, 10U);
                }
                TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
            }

            fail_transfer = 0U;
        }

        TEST_ASSERT_TRUE(at > 20U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A card that leaves, at any step: told in good time, and found again when it is back.
 */
static void test_a_card_that_leaves(void)
{
    pn532_card_t kind;
    uint8_t      data[40];
    uint32_t     at;
    pn532_err_t  err;
    uint64_t     start;

    for (kind = PN532_CARD_CLASSIC_1K; kind <= PN532_CARD_NTAG213; kind++)
    {
        err = PN532_ERR_NO_CARD;

        for (at = 1U; err != PN532_ERR_NONE; at++)
        {
            (void)put_card(0U, kind, 7U);
            init_reader();
            exchanges = 0U;
            leave_at  = at;
            start     = now;

            err = find_read_write(data);
            TEST_ASSERT_TRUE((err == PN532_ERR_NO_CARD) || (err == PN532_ERR_NONE));
            TEST_ASSERT_TRUE((now - start) < (500U * MS));

            leave_at = 0U;
            if (err == PN532_ERR_NO_CARD)
            {
                TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
                put_back(&cards[0]);
                TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_find(&reader));
                TEST_ASSERT_EQUAL(kind, reader.data.card);
                TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 5U, data, 40U));
            }
        }

        TEST_ASSERT_TRUE(at > 8U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A reader that never comes to an end is given up on, and works again when it can.
 */
static void test_a_reader_that_hangs(void)
{
    uint64_t start;
    uint8_t  data[16];
    uint8_t  i;
    card_t   *card;

    faulty = true;

    for (i = 1U; i <= 2U; i++)
    {
        card       = find_card(PN532_CARD_CLASSIC_1K, 4U);
        chip.stuck = i;
        start      = now;
        TEST_ASSERT_EQUAL((i == 1U) ? PN532_ERR_TIMEOUT : PN532_ERR_NO_DEVICE, pn532_find(&reader));
        TEST_ASSERT_TRUE((now - start) >= ((i == 1U) ? (500U * MS) : (20U * MS)));
        TEST_ASSERT_TRUE((now - start) < ((i == 1U) ? (510U * MS) : (30U * MS)));

        chip.stuck = 0U;
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
        check_range(card, 0U, data, 16U);
        TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
    }

    (void)find_card(PN532_CARD_APDU, 4U);
    chip.stuck = 1U;
    start      = now;
    TEST_ASSERT_EQUAL(PN532_ERR_TIMEOUT, pn532_exchange(&reader, data, 16U, data, 16U));
    TEST_ASSERT_TRUE((now - start) >= (10000U * MS));
    TEST_ASSERT_TRUE((now - start) < (10050U * MS));
}

/*****************************************************************************************************/
/**
 * @brief A reader that was pulled out is told, and never as a card. Put back, it works.
 */
static void test_a_reader_pulled_out(void)
{
    uint8_t data[16];
    uint8_t line;
    card_t  *card;

    faulty = true;

    for (line = 0U; line < 2U; line++)
    {
        card         = find_card(PN532_CARD_CLASSIC_1K, 4U);
        chip.present = false;
        chip.line    = (line == 0U) ? 0x00U : 0xFFU;

        TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_read(&reader, 0U, data, 16U));
        TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_find(&reader));
        TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_find(&reader));

        chip.present = true;
        chip_reset();
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
        check_range(card, 0U, data, 16U);
    }
}

/*****************************************************************************************************/
/**
 * @brief A reader whose power failed for a moment has lost its settings, and gets them again.
 */
static void test_a_dip_of_the_power(void)
{
    uint8_t data[16];
    card_t  *card = find_card(PN532_CARD_CLASSIC_1K, 4U);

    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
    chip_reset();
    now += 20U * MS;

    TEST_ASSERT_EQUAL(PN532_ERR_NO_DEVICE, pn532_find(&reader));
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
    TEST_ASSERT_EQUAL_UINT8(2U, chip.retries);
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 16U));
    check_range(card, 0U, data, 16U);
}

/*****************************************************************************************************/
/**
 * @brief Every call as a job that process() moves on, and all others refused meanwhile.
 */
static void test_jobs(void)
{
    static const uint8_t key[6] = { 0 };
    static uint8_t       data[262];
    uint8_t              more[16] = { 0 };
    uint8_t              job;
    card_t               *card = put_card(0U, PN532_CARD_CLASSIC_1K, 4U);
    pn532_err_t          err;

    init_reader();

    for (job = 0U; job < 8U; job++)
    {
        if (job == 6U)
        {
            check_range(card, 7U, data, 60U);
            check_range(card, 300U, data, 60U);
            TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[9], more, 16U);
            TEST_ASSERT_EQUAL_HEX8_ARRAY(card->memory[10], more, 16U);
            card = find_card(PN532_CARD_APDU, 7U);
        }

        switch (job)
        {
            case 0U: err = pn532_find_nb(&reader); break;
            case 1U: err = pn532_read_nb(&reader, 7U, data, 60U); break;
            case 2U: err = pn532_write_nb(&reader, 300U, data, 60U); break;
            case 3U: err = pn532_read_block_nb(&reader, 9U, more); break;
            case 4U: err = pn532_write_block_nb(&reader, 10U, more); break;
            case 6U:
                card->says = 262U;
                err        = pn532_exchange_nb(&reader, key, 6U, data, 262U);
                break;
            default: err = pn532_find_nb(&reader); break;
        }
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, err);
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_process(&reader));

        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_find(&reader));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_find_nb(&reader));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_read(&reader, 0U, more, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_write_nb(&reader, 0U, more, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_read_block(&reader, 4U, more));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_write_block_nb(&reader, 4U, more));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_exchange(&reader, key, 6U, more, 1U));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_set_key(&reader, PN532_KEY_A, key));
        TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_set_password(&reader, key));

        TEST_ASSERT_EQUAL(((job == 5U) || (job == 7U)) ? PN532_ERR_NO_CARD : PN532_ERR_NONE,
                          run_job());
    }

    TEST_ASSERT_EQUAL_UINT16(262U, reader.data.answer_len);
    TEST_ASSERT_EQUAL_HEX8(said(key, 6U, 261U), data[261]);
}

/*****************************************************************************************************/
/**
 * @brief A loop that comes back late finds the answers, and does not take them for a timeout.
 */
static void test_a_slow_loop(void)
{
    uint8_t     data[60];
    card_t      *card = put_card(0U, PN532_CARD_CLASSIC_1K, 4U);
    pn532_err_t err;
    uint8_t     i;

    init_reader();

    for (i = 0U; i < 3U; i++)
    {
        /* The last time after a failure, with the set up before all else. */
        if (i == 2U)
        {
            faulty        = true;
            fail_transfer = transfers + 1U;
            TEST_ASSERT_EQUAL(PN532_ERR_SPI, pn532_find(&reader));
        }

        err = (i == 0U) ? pn532_find_nb(&reader) : pn532_read_nb(&reader, 0U, data, 60U);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, err);

        do
        {
            now += 20000U * MS;
            err  = pn532_process(&reader);
        }
        while (err == PN532_ERR_BUSY);

        TEST_ASSERT_EQUAL(PN532_ERR_NONE, err);
    }

    check_range(card, 0U, data, 60U);

    /* Late for the word that the command was taken, and soon after it for the answer. */
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read_nb(&reader, 0U, data, 60U));
    now += 1000U * MS;
    TEST_ASSERT_EQUAL(PN532_ERR_BUSY, pn532_process(&reader));
    TEST_ASSERT_EQUAL(PN532_ERR_NONE, run_job());
}

/*****************************************************************************************************/
/**
 * @brief The calls that wait pause between their questions.
 */
static void test_the_wait_pauses(void)
{
    uint64_t start;

    init_reader();
    pauses = 0U;
    start  = now;
    TEST_ASSERT_EQUAL(PN532_ERR_NO_CARD, pn532_find(&reader));
    TEST_ASSERT_TRUE(pauses > 0U);

    /* Three types, each called three times. */
    TEST_ASSERT_TRUE((now - start) < (75U * MS));
    TEST_ASSERT_EQUAL_UINT32(3U, exchanges);
}

/*****************************************************************************************************/
/**
 * @brief The tick may run over in the middle of a job.
 */
static void test_the_tick_runs_over(void)
{
    const uint64_t over = (uint64_t)0x100000000U * MS;
    uint8_t        data[60];
    uint32_t       at   = 0U;
    card_t         *card;

    /* At every ms of it, up to where all is done before the tick runs over. */
    do
    {
        at++;
        now            = over - ((uint64_t)at * MS);
        chip.field_off = 0U;
        chip.ready     = 0U;
        card           = find_card(PN532_CARD_CLASSIC_1K, 4U);
        TEST_ASSERT_EQUAL(PN532_ERR_NONE, pn532_read(&reader, 0U, data, 60U));
        check_range(card, 0U, data, 60U);
        chip_reset();
    }
    while (now >= over);

    TEST_ASSERT_TRUE(at > 40U);
}

/*****************************************************************************************************/
/**
 * @brief A NULL is a bug of the caller, and lands in assert_param.
 */
static void test_null_pointers_are_caught_by_assert(void)
{
    static uint8_t data[16];
    volatile int   i;

    init_reader();
    assert_expected = true;

    for (i = 0; i < NULL_CALLS; i++)
    {
        if (setjmp(assert_jump) == 0)
        {
            switch (i)
            {
                case 0: (void)pn532_init(NULL, &hspi, &port, GPIO_PIN_4); break;
                case 1: (void)pn532_init(&reader, NULL, &port, GPIO_PIN_4); break;
                case 2: (void)pn532_init(&reader, &hspi, NULL, GPIO_PIN_4); break;
                case 3: (void)pn532_set_key(NULL, PN532_KEY_A, data); break;
                case 4: (void)pn532_set_key(&reader, PN532_KEY_A, NULL); break;
                case 5: (void)pn532_set_password(NULL, data); break;
                case 6: (void)pn532_find(NULL); break;
                case 7: (void)pn532_read(NULL, 0U, data, 1U); break;
                case 8: (void)pn532_read(&reader, 0U, NULL, 1U); break;
                case 9: (void)pn532_write(NULL, 0U, data, 1U); break;
                case 10: (void)pn532_write(&reader, 0U, NULL, 1U); break;
                case 11: (void)pn532_read_block(&reader, 0U, NULL); break;
                case 12: (void)pn532_write_block(&reader, 0U, NULL); break;
                case 13: (void)pn532_process(NULL); break;
                case 14: (void)pn532_read_block(NULL, 0U, data); break;
                case 15: (void)pn532_write_block(NULL, 0U, data); break;
                case 16: (void)pn532_exchange(NULL, data, 1U, data, 1U); break;
                case 17: (void)pn532_exchange(&reader, NULL, 1U, data, 1U); break;
                case 18: (void)pn532_exchange(&reader, data, 1U, NULL, 1U); break;
                case 19: (void)pn532_exchange_nb(NULL, data, 1U, data, 1U); break;
                case 20: (void)pn532_exchange_nb(&reader, NULL, 1U, data, 1U); break;
                case 21: (void)pn532_exchange_nb(&reader, data, 1U, NULL, 1U); break;
                default: (void)pn532_find_nb(NULL); break;
            }

            TEST_FAIL_MESSAGE("a NULL went through");
        }
    }

    TEST_ASSERT_EQUAL_UINT32(NULL_CALLS, asserts);
}

/*
 * ****************************************************************************************************
 * Main
 * ****************************************************************************************************
*/

int main(void)
{
    uint8_t i;

    UNITY_BEGIN();

    for (i = 0U; i < 2U; i++)
    {
        rtos = (i == 0U);
        RUN_TEST(test_init);
        RUN_TEST(test_init_refuses_a_wrong_spi);
        RUN_TEST(test_init_finds_no_reader);
        RUN_TEST(test_init_of_another_chip);
        RUN_TEST(test_init_waits_for_a_slow_reader);
        RUN_TEST(test_init_reports_a_failed_transfer);
        RUN_TEST(test_init_wakes_what_lies_there);
        RUN_TEST(test_the_other_bit_order);
        RUN_TEST(test_finds_every_kind);
        RUN_TEST(test_tells_a_card_by_its_sak);
        RUN_TEST(test_a_relative_is_an_ultralight);
        RUN_TEST(test_finds_a_card_once);
        RUN_TEST(test_finds_a_phone_once);
        RUN_TEST(test_another_card_in_its_place);
        RUN_TEST(test_cards_at_once);
        RUN_TEST(test_a_card_that_is_none);
        RUN_TEST(test_reads_every_byte);
        RUN_TEST(test_writes_only_what_is_meant);
        RUN_TEST(test_refuses_what_is_not_there);
        RUN_TEST(test_no_card_to_read);
        RUN_TEST(test_blocks_by_number);
        RUN_TEST(test_changes_the_keys);
        RUN_TEST(test_a_wrong_key);
        RUN_TEST(test_opens_a_sector_once);
        RUN_TEST(test_a_password);
        RUN_TEST(test_a_password_and_other_cards);
        RUN_TEST(test_a_refusal);
        RUN_TEST(test_goes_back_to_several_pages);
        RUN_TEST(test_a_lost_bit);
        RUN_TEST(test_lost_twice);
        RUN_TEST(test_lost_here_and_there);
        RUN_TEST(test_an_answer_of_another_length);
        RUN_TEST(test_another_card_during_a_read);
        RUN_TEST(test_exchange);
        RUN_TEST(test_exchange_refuses);
        RUN_TEST(test_exchange_goes_wrong);
        RUN_TEST(test_an_answer_too_long);
        RUN_TEST(test_every_bit_on_the_wires);
        RUN_TEST(test_an_old_answer);
        RUN_TEST(test_frames_that_cannot_be);
        RUN_TEST(test_a_failed_transfer);
        RUN_TEST(test_a_card_that_leaves);
        RUN_TEST(test_a_reader_that_hangs);
        RUN_TEST(test_a_reader_pulled_out);
        RUN_TEST(test_a_dip_of_the_power);
        RUN_TEST(test_jobs);
        RUN_TEST(test_a_slow_loop);
        RUN_TEST(test_the_wait_pauses);
        RUN_TEST(test_the_tick_runs_over);
        RUN_TEST(test_null_pointers_are_caught_by_assert);
    }

    return UNITY_END();
}
