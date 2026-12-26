/**
 * @file        pn532.c
 * @brief       PN532 card reader, for cards of ISO 14443 A and B and for FeliCa, on the STM32 HAL.
 *
 * @author      Nima Askari (NimaLTD)
 * @website     https://nimaltd.com
 * @email       nima.askari@gmail.com
 * @github      https://www.github.com/nimaltd
 * @linkedin    https://www.linkedin.com/in/nimaltd
 * @youtube     https://www.youtube.com/@nimaltd
 * @instagram   https://instagram.com/github.nimaltd
 *
 * @copyright   (c) 2026 Nima Askari (NimaLTD)
 *              SPDX-License-Identifier: Apache-2.0
 *              See LICENSE.md in the project root for the full license text.
 */

/*
 * ****************************************************************************************************
 * Includes
 * ****************************************************************************************************
*/

#include "pn532.h"

#include <stddef.h>
#include <string.h>

#include "osal.h"

/*
 * ****************************************************************************************************
 * Macros
 * ****************************************************************************************************
*/

/* The first byte of a transfer says what it is for. */
#define PN532_SPI_WRITE         0x01U
#define PN532_SPI_STATUS        0x02U
#define PN532_SPI_READ          0x03U

/* In the status: a frame is there to be read. */
#define PN532_READY             0x01U

/* A frame: 00 00 FF, its length and a check byte of that, one of these two, the command, its
   data, a check byte and 00. A length of FF FF says that the real one follows in 2 bytes. */
#define PN532_TO_READER         0xD4U
#define PN532_FROM_READER       0xD5U
#define PN532_LONG              0xFFU
#define PN532_LONGEST           265U    /**< Of all that a length counts. */

/* Commands of the reader. The answer to one begins with the next number. */
#define PN532_COMMAND_INFO      0x02U
#define PN532_COMMAND_SAM       0x14U
#define PN532_COMMAND_SETTING   0x32U
#define PN532_COMMAND_EXCHANGE  0x40U   /**< The reader knows what the card is, and helps.  */
#define PN532_COMMAND_THROUGH   0x42U   /**< The bytes go to the card as they are.          */
#define PN532_COMMAND_LIST      0x4AU   /**< Call the cards of one type, and pick one.      */

/* In place of a command: the reader has taken the last one. */
#define PN532_TAKEN             0x00U

/* The settings. */
#define PN532_SETTING_FIELD     0x01U
#define PN532_SETTING_RETRIES   0x05U

/* How often it calls again before it says that there is no card. A card that is awake takes
   the first call for an error. */
#define PN532_RETRIES           2U

/* The types of card, for PN532_COMMAND_LIST. */
#define PN532_TYPE_A            0x00U
#define PN532_TYPE_FELICA       0x01U   /**< At 212 kbit/s, which every one of them knows.  */
#define PN532_TYPE_B            0x03U

/* The number the reader gives to the first card it lists. */
#define PN532_TARGET            0x01U

/* What the reader says of an exchange with a card. */
#define PN532_STATUS_ERROR      0x3FU   /**< The bits with the error.                       */
#define PN532_STATUS_MORE       0x40U   /**< The card has more to say than fits.            */
#define PN532_STATUS_SILENT     0x01U
#define PN532_STATUS_FORM       0x13U   /**< No answer of the kind that was due, as a no is. */
#define PN532_STATUS_KEY        0x14U
#define PN532_STATUS_GONE       0x2BU   /**< A card of type B has left.                     */

/* The chip, as it names itself. */
#define PN532_CHIP              0x32U

/* What a card is told. */
#define PN532_CARD_READ         0x30U   /**< 16 bytes.                                      */
#define PN532_CARD_READ_PAGES   0x3AU   /**< From one page to another, on an NTAG.          */
#define PN532_CARD_WRITE        0xA0U   /**< 16 bytes.                                      */
#define PN532_CARD_WRITE_PAGE   0xA2U   /**< 4 bytes.                                       */
#define PN532_CARD_VERSION      0x60U
#define PN532_CARD_PASSWORD     0x1BU
#define PN532_CARD_AGAIN        0xB2U   /**< Say that again: a card with commands answers.  */
#define PN532_CARD_AGAIN_B      0xBAU   /**< The same with the card's number behind it.     */

/* In a SAK. */
#define PN532_SAK_APDU          0x20U
#define PN532_SAK_CLASSIC       0x08U

/* A number longer than 4 bytes goes out in parts of 3 with this in front, and a last of 4. */
#define PN532_PART              0x88U
#define PN532_PART_SIZE         3U
#define PN532_LAST_SIZE         4U

/* The chip may sleep, and needs up to 2 ms with its chip select low to wake up. Just after
   the power came on it does not hear all it is told, so it is told again for a while. */
#define PN532_WAKE_MS           3U
#define PN532_START_MS          100U

/* The datasheet gives the reader 15 ms to say that it has taken a command. A step ends in
   0.2 s, whatever the card does. A card may take 5 s over a command, and ask for more. */
#define PN532_TAKEN_MS          20U
#define PN532_STEP_MS           500U
#define PN532_EXCHANGE_MS       10000U

/* A card forgets all in 5 ms without the field. Two ticks 6 apart are more than 5 ms apart. */
#define PN532_REST_MS           6U

/* What goes over the SPI in one call of the HAL. At the slowest clock it takes under 5 ms. */
#define PN532_CHUNK_SIZE        16U
#define PN532_SPI_TIMEOUT_MS    20U

/* The longest command but for an exchange: a block, and its number. */
#define PN532_FRAME_SIZE        (4U + PN532_BLOCK_SIZE)

/* What is kept of an answer: a block, and what the reader says of it. */
#define PN532_ANSWER_SIZE       (1U + PN532_BLOCK_SIZE)

/* A Classic has sectors of 4 blocks, and from block 128 on of 16. The last block of each
   has its keys, and block 0 is the maker's. */
#define PN532_SMALL_SECTORS     32U
#define PN532_SMALL_BLOCKS      4U
#define PN532_LARGE_BLOCKS      16U
#define PN532_LARGE_FROM        128U

/* The other cards have pages of 4 bytes, and the first that is free is page 4. */
#define PN532_PAGE_SIZE         4U
#define PN532_FIRST_PAGE        4U

/* No sector is open. */
#define PN532_SECTOR_NONE       0xFFU

/*
 * ****************************************************************************************************
 * Types
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief What a job is.
 */
typedef enum
{
    PN532_JOB_INIT     = 0, /**< Set up the reader.       */
    PN532_JOB_FIND     = 1, /**< Look for a new card.     */
    PN532_JOB_READ     = 2, /**< Read from the card.      */
    PN532_JOB_WRITE    = 3, /**< Write to the card.       */
    PN532_JOB_EXCHANGE = 4, /**< Send it a command.       */

} pn532_job_t;

/*****************************************************************************************************/
/**
 * @brief Where the card that was found is with the reader.
 */
typedef enum
{
    PN532_LINK_NONE  = 0, /**< There is none.                                           */
    PN532_LINK_LOST  = 1, /**< It has to be called again, by the number that is known.  */
    PN532_LINK_AWAKE = 2, /**< It listens.                                              */

} pn532_link_t;

/*****************************************************************************************************/
/**
 * @brief What a job is doing: the command that is out. The order is that of pn532_start().
 */
typedef enum
{
    PN532_STEP_IDLE     = 0,  /**< No job.                                                */
    PN532_STEP_SAM      = 1,  /**< Wake the reader up, and have it work for itself alone. */
    PN532_STEP_INFO     = 2,  /**< Ask what it is.                                        */
    PN532_STEP_RETRIES  = 3,  /**< Say how often it is to call.                           */
    PN532_STEP_OFF      = 4,  /**< Turn the field off.                                    */
    PN532_STEP_REST     = 5,  /**< Leave it off for a while. No command.                  */
    PN532_STEP_CHECK    = 6,  /**< See if a card that takes commands is still there.      */
    PN532_STEP_CALL     = 7,  /**< Call a card by the number that is known.               */
    PN532_STEP_LIST_A   = 8,  /**< Look for a card of type A.                             */
    PN532_STEP_LIST_B   = 9,  /**< Look for one of type B.                                */
    PN532_STEP_LIST_F   = 10, /**< Look for a FeliCa.                                     */
    PN532_STEP_VERSION  = 11, /**< Ask the card what it is.                               */
    PN532_STEP_KEY      = 12, /**< Open a sector of a Classic with the key.               */
    PN532_STEP_PASSWORD = 13, /**< Open an NTAG with the password.                        */
    PN532_STEP_READ     = 14, /**< Read a block, or some pages.                           */
    PN532_STEP_BLOCK    = 15, /**< Write a block.                                         */
    PN532_STEP_PAGE     = 16, /**< Write a page.                                          */
    PN532_STEP_EXCHANGE = 17, /**< Send the caller's command.                             */

} pn532_step_t;

/*****************************************************************************************************/
/**
 * @brief What came back from the reader.
 */
typedef struct
{
    uint8_t  data[PN532_ANSWER_SIZE]; /**< The first bytes after the command's number.     */
    uint16_t len;                     /**< How many came, which may be more.               */
    uint8_t  code;                    /**< Which command it answers, or PN532_TAKEN.       */

} pn532_answer_t;

/*****************************************************************************************************/
/**
 * @brief The part of a read or write that one block, or a few pages, take.
 */
typedef struct
{
    uint8_t block;  /**< The first block.                    */
    uint8_t offset; /**< Where in it the bytes begin.        */
    uint8_t len;    /**< How many of the caller's bytes.     */

} pn532_piece_t;

/*****************************************************************************************************/
/**
 * @brief How much memory a card has.
 */
typedef struct
{
    uint16_t size;   /**< The bytes that are yours.                                     */
    uint16_t blocks; /**< The blocks of a Classic. The others with pages refuse by themselves. */

} pn532_memory_t;

/*
 * ****************************************************************************************************
 * Constants
 * ****************************************************************************************************
*/

/** By pn532_card_t. */
static const pn532_memory_t pn532_memory[] =
{
    { 0U, 0U }, { 224U, 20U }, { 752U, 64U }, { 3440U, 256U },
    { 48U, 256U }, { 144U, 256U }, { 504U, 256U }, { 888U, 256U },
    { 0U, 0U }, { 0U, 0U }, { 0U, 0U },
};

/*
 * ****************************************************************************************************
 * Private function prototypes
 * ****************************************************************************************************
*/

static pn532_err_t   pn532_wait(pn532_t *handle, pn532_err_t err);
static pn532_err_t   pn532_access(pn532_t *handle, pn532_job_t job, bool raw, uint16_t address,
                                  uint8_t *target, const uint8_t *source, uint16_t len);
static pn532_err_t   pn532_begin(pn532_t *handle, pn532_job_t job);
static void          pn532_end(pn532_t *handle, pn532_err_t result);
static pn532_step_t  pn532_first(const pn532_t *handle);
static pn532_step_t  pn532_next(const pn532_t *handle);
static pn532_err_t   pn532_judge(pn532_t *handle, const pn532_answer_t *answer,
                                 pn532_step_t *next);
static pn532_err_t   pn532_called(pn532_t *handle, const pn532_answer_t *answer,
                                  pn532_step_t *next);
static bool          pn532_listed(uint8_t type, const pn532_answer_t *answer,
                                  pn532_data_t *data);
static pn532_card_t  pn532_by_sak(uint8_t sak);
static void          pn532_name(pn532_t *handle, pn532_card_t card);
static pn532_piece_t pn532_piece(const pn532_t *handle);
static uint8_t       pn532_pages(pn532_piece_t piece);
static bool          pn532_reads_pages(const pn532_t *handle);
static bool          pn532_is_classic(const pn532_t *handle);
static bool          pn532_is_ntag(const pn532_t *handle);
static uint8_t       pn532_unit(const pn532_t *handle);
static uint8_t       pn532_sector(uint8_t block);
static bool          pn532_is_trailer(uint8_t block);
static bool          pn532_trailer_ok(const uint8_t *trailer);
static pn532_err_t   pn532_start(pn532_t *handle, pn532_step_t step);
static pn532_err_t   pn532_send(pn532_t *handle, const uint8_t *data, uint8_t len,
                                const uint8_t *more, uint16_t more_len);
static pn532_err_t   pn532_receive(pn532_t *handle, pn532_answer_t *answer);
static pn532_err_t   pn532_frame(const pn532_t *handle, pn532_answer_t *answer);
static pn532_err_t   pn532_body(const pn532_t *handle, const uint8_t *head,
                                pn532_answer_t *answer);
static void          pn532_select(const pn532_t *handle, bool on);
static pn532_err_t   pn532_move(const pn532_t *handle, const uint8_t *out, uint8_t *in,
                                uint16_t len);
static uint8_t       pn532_turn(const pn532_t *handle, uint8_t value);

/*
 * ****************************************************************************************************
 * Public function implementations
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Set up one reader, and check that it answers. Not from an interrupt.
 *
 * @param[out] handle   The reader's handle.
 * @param[in]  hspi     An SPI CubeMX has set up: 8 bits, CPOL Low, CPHA 1 Edge, 5 MHz at most.
 * @param[in]  cs_port  The port of the chip select pin, as GPIOA.
 * @param[in]  cs_pin   The chip select pin, as GPIO_PIN_4, a push pull output set high.
 * @return PN532_ERR_NONE, or the PN532_ERR_ value that says what went wrong.
 */
pn532_err_t pn532_init(pn532_t *handle, SPI_HandleTypeDef *hspi, GPIO_TypeDef *cs_port,
                       uint16_t cs_pin)
{
    pn532_err_t err = PN532_ERR_INVALID;

    assert_param(handle != NULL);
    assert_param(hspi != NULL);
    assert_param(cs_port != NULL);

    /* No SPI marks the handle as not set up, and every call refuses it. Zeros are no card,
       no password and no job. */
    (void)memset(handle, 0, sizeof(*handle));
    (void)memset(handle->priv.key, 0xFF, sizeof(handle->priv.key));
    handle->priv.key_type = PN532_KEY_A;

    /* CubeMX's own choice on some families is 4 bits. */
    if ((hspi->Init.CLKPolarity == SPI_POLARITY_LOW) && (hspi->Init.CLKPhase == SPI_PHASE_1EDGE) &&
        (hspi->Init.DataSize == SPI_DATASIZE_8BIT))
    {
        handle->priv.hspi    = hspi;
        handle->priv.cs_port = cs_port;
        handle->priv.cs_pin  = cs_pin;
        pn532_select(handle, false);

        /* The set up is what comes first, and this job is no more than that. */
        handle->priv.before = (uint8_t)PN532_STEP_SAM;
        err                 = pn532_wait(handle, pn532_begin(handle, PN532_JOB_INIT));

        /* For pn532_process(), which is not to tell of a card before one was looked for. */
        handle->priv.result = PN532_ERR_NO_CARD;
    }

    if (err != PN532_ERR_NONE)
    {
        handle->priv.hspi = NULL;
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Set the key for MIFARE Classic cards. Not while a job runs.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @param[in]     type    PN532_KEY_A or PN532_KEY_B.
 * @param[in]     key     Its 6 bytes.
 * @return PN532_ERR_NONE, PN532_ERR_INVALID or PN532_ERR_BUSY.
 */
pn532_err_t pn532_set_key(pn532_t *handle, pn532_key_t type, const uint8_t key[PN532_KEY_SIZE])
{
    pn532_err_t err = PN532_ERR_INVALID;

    assert_param(handle != NULL);
    assert_param(key != NULL);

    if ((handle->priv.hspi != NULL) && ((type == PN532_KEY_A) || (type == PN532_KEY_B)))
    {
        if (handle->priv.step != (uint8_t)PN532_STEP_IDLE)
        {
            err = PN532_ERR_BUSY;
        }
        else
        {
            (void)memcpy(handle->priv.key, key, PN532_KEY_SIZE);
            handle->priv.key_type = type;

            /* The sector that is open was opened with the key before. */
            handle->priv.sector = PN532_SECTOR_NONE;
            err                 = PN532_ERR_NONE;
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Set the password for NTAG cards that have one. Not while a job runs.
 *
 * @param[in,out] handle    Handle from pn532_init().
 * @param[in]     password  Its 4 bytes, or NULL for cards with none.
 * @return PN532_ERR_NONE, PN532_ERR_INVALID or PN532_ERR_BUSY.
 */
pn532_err_t pn532_set_password(pn532_t *handle, const uint8_t password[PN532_PASSWORD_SIZE])
{
    pn532_err_t err = PN532_ERR_INVALID;

    assert_param(handle != NULL);

    if (handle->priv.hspi != NULL)
    {
        if (handle->priv.step != (uint8_t)PN532_STEP_IDLE)
        {
            err = PN532_ERR_BUSY;
        }
        else
        {
            if (password != NULL)
            {
                (void)memcpy(handle->priv.password, password, PN532_PASSWORD_SIZE);
            }

            handle->priv.has_password = (password != NULL);
            handle->priv.sector       = PN532_SECTOR_NONE;
            err                       = PN532_ERR_NONE;
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Look once for a card that was not there before. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @return PN532_ERR_NONE with the card in data, PN532_ERR_NO_CARD, or what went wrong.
 */
pn532_err_t pn532_find(pn532_t *handle)
{
    return pn532_wait(handle, pn532_find_nb(handle));
}

/*****************************************************************************************************/
/**
 * @brief Read from the card's own memory. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from pn532_init(), after a pn532_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[out]    data     Where they go.
 * @param[in]     len      How many, up to the end of data.size.
 * @return PN532_ERR_NONE, or the PN532_ERR_ value that says what went wrong.
 */
pn532_err_t pn532_read(pn532_t *handle, uint16_t address, void *data, uint16_t len)
{
    return pn532_wait(handle, pn532_read_nb(handle, address, data, len));
}

/*****************************************************************************************************/
/**
 * @brief Write to the card's own memory. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from pn532_init(), after a pn532_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[in]     data     The bytes.
 * @param[in]     len      How many, up to the end of data.size.
 * @return PN532_ERR_NONE, or the PN532_ERR_ value that says what went wrong.
 */
pn532_err_t pn532_write(pn532_t *handle, uint16_t address, const void *data, uint16_t len)
{
    return pn532_wait(handle, pn532_write_nb(handle, address, data, len));
}

/*****************************************************************************************************/
/**
 * @brief Read one block by the card's own number for it. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init(), after a pn532_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[out]    data    Room for 16 bytes. A page fills the first 4.
 * @return PN532_ERR_NONE, or the PN532_ERR_ value that says what went wrong.
 */
pn532_err_t pn532_read_block(pn532_t *handle, uint8_t block, uint8_t data[PN532_BLOCK_SIZE])
{
    return pn532_wait(handle, pn532_read_block_nb(handle, block, data));
}

/*****************************************************************************************************/
/**
 * @brief Write one block by the card's own number for it. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init(), after a pn532_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[in]     data    16 bytes for a Classic, 4 for a page.
 * @return PN532_ERR_NONE, or the PN532_ERR_ value that says what went wrong.
 */
pn532_err_t pn532_write_block(pn532_t *handle, uint8_t block, const uint8_t *data)
{
    return pn532_wait(handle, pn532_write_block_nb(handle, block, data));
}

/*****************************************************************************************************/
/**
 * @brief Send a command to a card that takes them, and get its answer. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from pn532_init(), after a pn532_find().
 * @param[in]     command  An APDU, or for a FeliCa its frame, beginning with the length.
 * @param[in]     len      Its length, up to PN532_EXCHANGE_SIZE.
 * @param[out]    answer   Where the answer goes. data.answer_len says how long it is.
 * @param[in]     size     How much room there is.
 * @return PN532_ERR_NONE, or the PN532_ERR_ value that says what went wrong.
 */
pn532_err_t pn532_exchange(pn532_t *handle, const void *command, uint16_t len, void *answer,
                           uint16_t size)
{
    return pn532_wait(handle, pn532_exchange_nb(handle, command, len, answer, size));
}

/*****************************************************************************************************/
/**
 * @brief pn532_find() as a job. pn532_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
pn532_err_t pn532_find_nb(pn532_t *handle)
{
    assert_param(handle != NULL);

    return (handle->priv.hspi != NULL) ? pn532_begin(handle, PN532_JOB_FIND) : PN532_ERR_INVALID;
}

/*****************************************************************************************************/
/**
 * @brief pn532_read() as a job. pn532_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from pn532_init(), after a pn532_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[out]    data     Where they go. It has to stay until the job has ended.
 * @param[in]     len      How many, up to the end of data.size.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
pn532_err_t pn532_read_nb(pn532_t *handle, uint16_t address, void *data, uint16_t len)
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return pn532_access(handle, PN532_JOB_READ, false, address, (uint8_t *)data, NULL, len);
}

/*****************************************************************************************************/
/**
 * @brief pn532_write() as a job. pn532_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from pn532_init(), after a pn532_find().
 * @param[in]     address  The first byte. 0 is the first that is yours.
 * @param[in]     data     The bytes. They have to stay until the job has ended.
 * @param[in]     len      How many, up to the end of data.size.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
pn532_err_t pn532_write_nb(pn532_t *handle, uint16_t address, const void *data, uint16_t len)
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return pn532_access(handle, PN532_JOB_WRITE, false, address, NULL, (const uint8_t *)data, len);
}

/*****************************************************************************************************/
/**
 * @brief pn532_read_block() as a job. pn532_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init(), after a pn532_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[out]    data    Room for 16 bytes, which has to stay until the job has ended.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
pn532_err_t pn532_read_block_nb(pn532_t *handle, uint8_t block, uint8_t data[PN532_BLOCK_SIZE])
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return pn532_access(handle, PN532_JOB_READ, true, block, data, NULL, 0U);
}

/*****************************************************************************************************/
/**
 * @brief pn532_write_block() as a job. pn532_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init(), after a pn532_find().
 * @param[in]     block   The block of a Classic, or the page of another card.
 * @param[in]     data    16 bytes for a Classic, 4 for a page, until the job has ended.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
pn532_err_t pn532_write_block_nb(pn532_t *handle, uint8_t block, const uint8_t *data)
{
    assert_param(handle != NULL);
    assert_param(data != NULL);

    return pn532_access(handle, PN532_JOB_WRITE, true, block, NULL, data, 0U);
}

/*****************************************************************************************************/
/**
 * @brief pn532_exchange() as a job. pn532_process() moves it on. Not from an interrupt.
 *
 * @param[in,out] handle   Handle from pn532_init(), after a pn532_find().
 * @param[in]     command  An APDU, or for a FeliCa its frame, beginning with the length.
 * @param[in]     len      Its length, up to PN532_EXCHANGE_SIZE.
 * @param[out]    answer   Where the answer goes. It has to stay until the job has ended.
 * @param[in]     size     How much room there is.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
pn532_err_t pn532_exchange_nb(pn532_t *handle, const void *command, uint16_t len, void *answer,
                              uint16_t size)
{
    pn532_err_t err = PN532_ERR_INVALID;

    assert_param(handle != NULL);
    assert_param(command != NULL);
    assert_param(answer != NULL);

    /* Runs once. A check that fails breaks out to the one return at the end. */
    do
    {
        if (handle->priv.hspi == NULL)
        {
            break;
        }

        if (handle->priv.step != (uint8_t)PN532_STEP_IDLE)
        {
            err = PN532_ERR_BUSY;
            break;
        }

        if (handle->priv.link == (uint8_t)PN532_LINK_NONE)
        {
            err = PN532_ERR_NO_CARD;
            break;
        }

        if ((handle->data.card < PN532_CARD_APDU) || (len == 0U) || (len > PN532_EXCHANGE_SIZE))
        {
            break;
        }

        handle->data.answer_len = 0U;
        handle->priv.source     = (const uint8_t *)command;
        handle->priv.len        = len;
        handle->priv.target     = (uint8_t *)answer;
        handle->priv.room       = size;

        err = pn532_begin(handle, PN532_JOB_EXCHANGE);
    }
    while (false);

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Move the job on, and say how it goes. Returns at once. Not from an interrupt.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @return PN532_ERR_BUSY while a job runs, then how it ended.
 */
pn532_err_t pn532_process(pn532_t *handle)
{
    pn532_err_t    err;
    pn532_answer_t answer = { 0 };
    pn532_step_t   next   = PN532_STEP_IDLE;

    assert_param(handle != NULL);

    if (handle->priv.hspi == NULL)
    {
        err = PN532_ERR_INVALID;
    }
    else if (handle->priv.step == (uint8_t)PN532_STEP_IDLE)
    {
        err = handle->priv.result;
    }
    else
    {
        if (handle->priv.step == (uint8_t)PN532_STEP_REST)
        {
            err = ((HAL_GetTick() - handle->priv.start) < PN532_REST_MS) ? PN532_ERR_BUSY :
                                                                           PN532_ERR_NONE;
        }
        else
        {
            err = pn532_receive(handle, &answer);
        }

        if (err == PN532_ERR_NONE)
        {
            err = pn532_judge(handle, &answer, &next);
        }
        else if ((err == PN532_ERR_NO_DEVICE) && (handle->priv.step == (uint8_t)PN532_STEP_SAM) &&
                 ((HAL_GetTick() - handle->priv.wake) < PN532_START_MS))
        {
            /* It has not started yet. */
            next = PN532_STEP_SAM;
            err  = PN532_ERR_NONE;
        }
        else
        {
            /* It goes on, or it is over. */
        }

        if ((err == PN532_ERR_NONE) && (next != PN532_STEP_IDLE))
        {
            err = pn532_start(handle, next);
            if (err == PN532_ERR_NONE)
            {
                err = PN532_ERR_BUSY;
            }
        }

        if (err != PN532_ERR_BUSY)
        {
            pn532_end(handle, err);
        }
    }

    return err;
}

/*
 * ****************************************************************************************************
 * Private function implementations
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Wait for the job that was started, if it was. Other threads run meanwhile.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @param[in]     err     What the call that started it returned.
 * @return How it ended.
 */
static pn532_err_t pn532_wait(pn532_t *handle, pn532_err_t err)
{
    pn532_err_t result = err;

    /* A job refused started nothing, so there is nothing to wait for. */
    if (result == PN532_ERR_NONE)
    {
        do
        {
            osal_pause();
            result = pn532_process(handle);
        }
        while (result == PN532_ERR_BUSY);
    }

    return result;
}

/*****************************************************************************************************/
/**
 * @brief Start a read or a write.
 *
 * @param[in,out] handle   The handle.
 * @param[in]     job      PN532_JOB_READ or PN532_JOB_WRITE.
 * @param[in]     raw      true for one block by its number.
 * @param[in]     address  The first byte, or the block.
 * @param[out]    target   Where the bytes go, for a read.
 * @param[in]     source   The bytes, for a write.
 * @param[in]     len      How many. Of a block it is always all.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
static pn532_err_t pn532_access(pn532_t *handle, pn532_job_t job, bool raw, uint16_t address,
                                uint8_t *target, const uint8_t *source, uint16_t len)
{
    pn532_err_t    err    = PN532_ERR_INVALID;
    pn532_memory_t memory = pn532_memory[handle->data.card];

    /* Runs once. A check that fails breaks out to the one return at the end. */
    do
    {
        if (handle->priv.hspi == NULL)
        {
            break;
        }

        if (handle->priv.step != (uint8_t)PN532_STEP_IDLE)
        {
            err = PN532_ERR_BUSY;
            break;
        }

        if (handle->priv.link == (uint8_t)PN532_LINK_NONE)
        {
            err = PN532_ERR_NO_CARD;
            break;
        }

        if (raw)
        {
            if (address >= memory.blocks)
            {
                break;
            }

            /* A sector whose access bits do not fit together is lost for ever. */
            if ((job == PN532_JOB_WRITE) && pn532_is_classic(handle) &&
                pn532_is_trailer((uint8_t)address) && !pn532_trailer_ok(source))
            {
                break;
            }
        }
        else if ((len == 0U) || (address > memory.size) || (len > (memory.size - address)))
        {
            break;
        }
        else
        {
            /* It is all there. */
        }

        handle->priv.raw     = raw;
        handle->priv.address = address;
        handle->priv.target  = target;
        handle->priv.source  = source;
        handle->priv.len     = raw ? pn532_unit(handle) : len;
        handle->priv.done    = 0U;
        handle->priv.loaded  = false;

        err = pn532_begin(handle, job);
    }
    while (false);

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Start a job, unless one runs.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @param[in]     job     What it is.
 * @return PN532_ERR_NONE once started, or what went wrong.
 */
static pn532_err_t pn532_begin(pn532_t *handle, pn532_job_t job)
{
    pn532_err_t err = PN532_ERR_BUSY;

    if (handle->priv.step == (uint8_t)PN532_STEP_IDLE)
    {
        handle->priv.job     = (uint8_t)job;
        handle->priv.found   = false;
        handle->priv.again   = false;
        handle->priv.trouble = PN532_ERR_NONE;
        handle->priv.wake    = HAL_GetTick();

        err = pn532_start(handle, (handle->priv.before != (uint8_t)PN532_STEP_IDLE) ?
                                  (pn532_step_t)handle->priv.before : pn532_first(handle));
        if (err != PN532_ERR_NONE)
        {
            pn532_end(handle, err);
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief End the job.
 *
 * @param[in,out] handle  Handle from pn532_init().
 * @param[in]     result  How it ended.
 */
static void pn532_end(pn532_t *handle, pn532_err_t result)
{
    bool reader = (result == PN532_ERR_SPI) || (result == PN532_ERR_NO_DEVICE) ||
                  (result == PN532_ERR_TIMEOUT);

    /* Whatever it was, the reader may have lost its settings. The next job begins with them. */
    if (reader)
    {
        handle->priv.before = (uint8_t)PN532_STEP_SAM;
    }

    /* A look that ends with no new card is no error of the old one. */
    if ((result != PN532_ERR_NONE) && (handle->priv.link != (uint8_t)PN532_LINK_NONE) &&
        (reader || handle->priv.found || (handle->priv.job != (uint8_t)PN532_JOB_FIND)))
    {
        if (handle->priv.found || (handle->data.card >= PN532_CARD_APDU))
        {
            /* The caller was not told of it yet, or what the two had agreed on is lost. The
               next look finds it as a new one, once the field was off. */
            handle->priv.link = (uint8_t)PN532_LINK_NONE;

            if (!reader)
            {
                handle->priv.before = (uint8_t)PN532_STEP_OFF;
            }
        }
        else
        {
            /* It went to sleep, or did not hear all of it. The next job calls it again. */
            handle->priv.link = (uint8_t)PN532_LINK_LOST;
        }
    }

    handle->priv.result = result;
    handle->priv.step   = (uint8_t)PN532_STEP_IDLE;
}

/*****************************************************************************************************/
/**
 * @brief What a job begins with, when the reader is set up.
 *
 * @param[in] handle  Handle with a job.
 * @return The step, or PN532_STEP_IDLE when there is no more to do.
 */
static pn532_step_t pn532_first(const pn532_t *handle)
{
    pn532_step_t step = PN532_STEP_IDLE;

    if (handle->priv.job == (uint8_t)PN532_JOB_INIT)
    {
        /* That was all. */
    }
    else if (handle->priv.link == (uint8_t)PN532_LINK_NONE)
    {
        step = PN532_STEP_LIST_A;
    }
    else if ((handle->priv.job == (uint8_t)PN532_JOB_FIND) &&
             ((handle->data.card == PN532_CARD_APDU) || (handle->data.card == PN532_CARD_B)))
    {
        /* The card from before first. As long as it lies there it is no new one. */
        step = PN532_STEP_CHECK;
    }
    else if ((handle->priv.job == (uint8_t)PN532_JOB_FIND) ||
             (handle->priv.link == (uint8_t)PN532_LINK_LOST))
    {
        step = PN532_STEP_CALL;
    }
    else
    {
        step = pn532_next(handle);
    }

    return step;
}

/*****************************************************************************************************/
/**
 * @brief What the job has to do with a card that is awake.
 *
 * @param[in] handle  Handle with a job that is no look.
 * @return The next step, or PN532_STEP_IDLE when all is done.
 */
static pn532_step_t pn532_next(const pn532_t *handle)
{
    pn532_step_t  step  = PN532_STEP_IDLE;
    pn532_piece_t piece = pn532_piece(handle);

    if (handle->priv.job == (uint8_t)PN532_JOB_EXCHANGE)
    {
        step = PN532_STEP_EXCHANGE;
    }
    else if (handle->priv.done == handle->priv.len)
    {
        /* Nothing is left. */
    }
    else if (pn532_is_classic(handle) && (handle->priv.sector != pn532_sector(piece.block)))
    {
        step = PN532_STEP_KEY;
    }
    else if (pn532_is_ntag(handle) && handle->priv.has_password && (handle->priv.sector != 0U))
    {
        step = PN532_STEP_PASSWORD;
    }
    else if ((handle->priv.job == (uint8_t)PN532_JOB_READ) ||
             ((piece.len < pn532_unit(handle)) && !handle->priv.loaded))
    {
        step = PN532_STEP_READ;
    }
    else
    {
        step = pn532_is_classic(handle) ? PN532_STEP_BLOCK : PN532_STEP_PAGE;
    }

    return step;
}

/*****************************************************************************************************/
/**
 * @brief See what a step has brought, and what comes next.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[in]     answer  The answer.
 * @param[out]    next    The next step. PN532_STEP_IDLE stays when the job is done.
 * @return PN532_ERR_NONE when all is well, or how the job ended.
 */
static pn532_err_t pn532_judge(pn532_t *handle, const pn532_answer_t *answer, pn532_step_t *next)
{
    pn532_err_t   result  = PN532_ERR_NONE;
    pn532_piece_t piece   = pn532_piece(handle);
    pn532_err_t   refusal = PN532_ERR_CARD;
    uint8_t       status  = PN532_STATUS_ERROR;
    pn532_data_t  data;
    uint8_t       type;

    /* Most answers begin with how it went. */
    if (answer->len > 0U)
    {
        status = answer->data[0] & PN532_STATUS_ERROR;
    }

    /* A card that says no is one of these three to the reader. */
    if ((status == PN532_STATUS_SILENT) || (status == PN532_STATUS_FORM) ||
        (status == PN532_STATUS_KEY))
    {
        refusal = PN532_ERR_REFUSED;
    }

    switch ((pn532_step_t)handle->priv.step)
    {
        case PN532_STEP_SAM:
            *next = PN532_STEP_INFO;
            break;

        case PN532_STEP_INFO:
            if (answer->data[0] == PN532_CHIP)
            {
                handle->info.version  = answer->data[1];
                handle->info.revision = answer->data[2];
                *next                 = PN532_STEP_RETRIES;
            }
            else
            {
                result = PN532_ERR_NO_DEVICE;
            }
            break;

        case PN532_STEP_RETRIES:
            *next = PN532_STEP_OFF;
            break;

        case PN532_STEP_OFF:
            *next = PN532_STEP_REST;
            break;

        case PN532_STEP_REST:
            handle->priv.before = (uint8_t)PN532_STEP_IDLE;
            *next               = pn532_first(handle);
            break;

        case PN532_STEP_CHECK:
            if (status != PN532_STATUS_SILENT)
            {
                /* It said something, so it is there, and it is not new. */
                result = PN532_ERR_NO_CARD;
            }
            else if (!handle->priv.again)
            {
                handle->priv.again = true;
                *next              = PN532_STEP_CHECK;
            }
            else
            {
                /* If it is there after all, it has to forget what was before. */
                handle->priv.link = (uint8_t)PN532_LINK_NONE;
                *next             = PN532_STEP_OFF;
            }
            break;

        case PN532_STEP_CALL:
            result = pn532_called(handle, answer, next);
            break;

        case PN532_STEP_LIST_A:
        case PN532_STEP_LIST_B:
        case PN532_STEP_LIST_F:
            type = (handle->priv.step == (uint8_t)PN532_STEP_LIST_A) ? PN532_TYPE_A :
                   ((handle->priv.step == (uint8_t)PN532_STEP_LIST_B) ? PN532_TYPE_B :
                                                                       PN532_TYPE_FELICA);

            if (pn532_listed(type, answer, &data))
            {
                handle->data        = data;
                handle->priv.found  = true;
                handle->priv.link   = (uint8_t)PN532_LINK_AWAKE;
                handle->priv.sector = PN532_SECTOR_NONE;
                pn532_name(handle, data.card);

                /* An Ultralight, or an NTAG. It has to say which. */
                if (data.card == PN532_CARD_ULTRALIGHT)
                {
                    *next = PN532_STEP_VERSION;
                }
            }
            else if (type == PN532_TYPE_A)
            {
                *next = PN532_STEP_LIST_B;
            }
            else if (type == PN532_TYPE_B)
            {
                *next = PN532_STEP_LIST_F;
            }
            else
            {
                result = PN532_ERR_NO_CARD;
            }
            break;

        case PN532_STEP_VERSION:
            if ((status == 0U) && (answer->len == 9U))
            {
                /* An NTAG says so in byte 2, and how large it is in byte 6. */
                if ((answer->data[3] == 0x04U) && (answer->data[7] == 0x0FU))
                {
                    pn532_name(handle, PN532_CARD_NTAG213);
                }
                else if ((answer->data[3] == 0x04U) && (answer->data[7] == 0x11U))
                {
                    pn532_name(handle, PN532_CARD_NTAG215);
                }
                else if ((answer->data[3] == 0x04U) && (answer->data[7] == 0x13U))
                {
                    pn532_name(handle, PN532_CARD_NTAG216);
                }
                else
                {
                    /* Its relatives have the memory of an Ultralight at least. */
                }
            }
            else if (!handle->priv.again)
            {
                /* The first Ultralight does not know the question, and falls asleep. Asked
                   twice, an NTAG whose answer was lost is not taken for one. */
                *next = PN532_STEP_CALL;
            }
            else
            {
                handle->priv.link = (uint8_t)PN532_LINK_LOST;
            }
            break;

        case PN532_STEP_KEY:
            if ((status == 0U) && (answer->len == 1U))
            {
                handle->priv.sector = pn532_sector(piece.block);
                *next               = pn532_next(handle);
            }
            else
            {
                handle->priv.trouble = PN532_ERR_KEY;
                *next                = PN532_STEP_CALL;
            }
            break;

        case PN532_STEP_PASSWORD:
            if ((status == 0U) && (answer->len == 3U))
            {
                handle->priv.sector = 0U;
                *next               = pn532_next(handle);
            }
            else
            {
                /* Not a second time: a card may count the wrong ones, and close for ever. */
                handle->priv.again   = true;
                handle->priv.trouble = PN532_ERR_KEY;
                *next                = PN532_STEP_CALL;
            }
            break;

        case PN532_STEP_READ:
            if ((status == 0U) &&
                (answer->len == (1U + (pn532_reads_pages(handle) ?
                                       (pn532_pages(piece) * PN532_PAGE_SIZE) :
                                       PN532_BLOCK_SIZE))))
            {
                if (handle->priv.job == (uint8_t)PN532_JOB_READ)
                {
                    (void)memcpy(&handle->priv.target[handle->priv.done],
                                 &answer->data[1U + piece.offset], piece.len);
                    handle->priv.done += piece.len;
                }
                else
                {
                    /* For a write that is less than a block, the rest of it. */
                    (void)memcpy(handle->priv.block, &answer->data[1], PN532_BLOCK_SIZE);
                    handle->priv.loaded = true;
                }

                handle->priv.again = false;
                *next              = pn532_next(handle);
            }
            else
            {
                handle->priv.trouble = refusal;
                *next                = PN532_STEP_CALL;
            }
            break;

        case PN532_STEP_BLOCK:
        case PN532_STEP_PAGE:
            if ((status == 0U) && (answer->len == 1U))
            {
                handle->priv.done  += piece.len;
                handle->priv.loaded = false;
                handle->priv.again  = false;
                *next               = pn532_next(handle);
            }
            else
            {
                handle->priv.trouble = refusal;
                *next                = PN532_STEP_CALL;
            }
            break;

        case PN532_STEP_EXCHANGE:
            if ((status == PN532_STATUS_SILENT) || (status == PN532_STATUS_GONE))
            {
                result = PN532_ERR_NO_CARD;
            }
            else if (status != 0U)
            {
                result = PN532_ERR_CARD;
            }
            else
            {
                handle->data.answer_len = answer->len - 1U;

                if ((handle->data.answer_len > handle->priv.room) ||
                    ((answer->data[0] & PN532_STATUS_MORE) != 0U))
                {
                    result = PN532_ERR_INVALID;
                }
            }
            break;

        case PN532_STEP_IDLE:
        default:
            /* No job. */
            break;
    }

    return result;
}

/*****************************************************************************************************/
/**
 * @brief See if the card that was called by its number is there, and go on with it.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[in]     answer  Who answered.
 * @param[out]    next    The next step.
 * @return PN532_ERR_NONE to go on, or how the job ended.
 */
static pn532_err_t pn532_called(pn532_t *handle, const pn532_answer_t *answer, pn532_step_t *next)
{
    pn532_err_t  result = PN532_ERR_NONE;
    pn532_data_t data;
    uint8_t      type  = (handle->data.card == PN532_CARD_FELICA) ? PN532_TYPE_FELICA :
                                                                    PN532_TYPE_A;
    bool         there = pn532_listed(type, answer, &data) &&
                         (data.uid_len == handle->data.uid_len) &&
                         (memcmp(data.uid, handle->data.uid, data.uid_len) == 0);

    if (!there)
    {
        handle->priv.link = (uint8_t)PN532_LINK_NONE;

        if ((handle->priv.job == (uint8_t)PN532_JOB_FIND) && !handle->priv.found)
        {
            /* Another may be there. */
            *next = PN532_STEP_LIST_A;
        }
        else
        {
            result = PN532_ERR_NO_CARD;
        }
    }
    else
    {
        /* A card that was just picked has nothing open. */
        handle->priv.link   = (uint8_t)PN532_LINK_AWAKE;
        handle->priv.sector = PN532_SECTOR_NONE;

        if (handle->priv.found)
        {
            handle->priv.again = true;
            *next              = PN532_STEP_VERSION;
        }
        else if (handle->priv.job == (uint8_t)PN532_JOB_FIND)
        {
            /* It is the one from before. */
            result = PN532_ERR_NO_CARD;
        }
        else if (handle->priv.trouble == PN532_ERR_NONE)
        {
            *next = pn532_next(handle);
        }
        else if (!handle->priv.again)
        {
            /* It may have been a bit that was lost. */
            handle->priv.again = true;
            *next              = pn532_next(handle);
        }
        else
        {
            result = handle->priv.trouble;
        }
    }

    return result;
}

/*****************************************************************************************************/
/**
 * @brief Read which card was listed.
 *
 * @param[in]  type    The type that was called, a PN532_TYPE_ value.
 * @param[in]  answer  The reader's answer.
 * @param[out] data    The card.
 * @return true when there is one.
 */
static bool pn532_listed(uint8_t type, const pn532_answer_t *answer, pn532_data_t *data)
{
    uint8_t from;

    (void)memset(data, 0, sizeof(*data));

    if (type == PN532_TYPE_A)
    {
        /* How many, the reader's number for it, 2 bytes, the SAK, a length, the number. */
        data->sak     = answer->data[4];
        data->card    = pn532_by_sak(data->sak);
        data->uid_len = answer->data[5];
        from          = 6U;
    }
    else if (type == PN532_TYPE_B)
    {
        /* How many, the reader's number for it, 0x50, the number. */
        data->card    = PN532_CARD_B;
        data->uid_len = 4U;
        from          = 3U;
    }
    else
    {
        /* How many, the reader's number for it, a length, 0x01, the number. */
        data->card    = PN532_CARD_FELICA;
        data->uid_len = 8U;
        from          = 4U;
    }

    if (data->uid_len <= PN532_UID_SIZE)
    {
        (void)memcpy(data->uid, &answer->data[from], data->uid_len);
    }

    return (answer->data[0] == 1U) && (answer->len >= (from + data->uid_len)) &&
           ((type != PN532_TYPE_A) || (data->uid_len == 4U) || (data->uid_len == 7U) ||
            (data->uid_len == 10U));
}

/*****************************************************************************************************/
/**
 * @brief What a card of type A is, as far as its SAK tells.
 *
 * @param[in] sak  The SAK.
 * @return The kind. An NTAG is taken for an Ultralight.
 */
static pn532_card_t pn532_by_sak(uint8_t sak)
{
    pn532_card_t card = PN532_CARD_OTHER;

    if ((sak & PN532_SAK_APDU) != 0U)
    {
        card = PN532_CARD_APDU;
    }
    else if ((sak & PN532_SAK_CLASSIC) != 0U)
    {
        /* What has this bit but none of these sizes has the memory of a 1K at least. */
        card = ((sak & 0x11U) == 0x10U) ? PN532_CARD_CLASSIC_4K :
               (((sak & 0x11U) == 0x01U) ? PN532_CARD_MINI : PN532_CARD_CLASSIC_1K);
    }
    else if (sak == 0U)
    {
        card = PN532_CARD_ULTRALIGHT;
    }
    else
    {
        /* Its number is all there is to it. */
    }

    return card;
}

/*****************************************************************************************************/
/**
 * @brief Say what the card is, and with it how much memory it has.
 *
 * @param[in,out] handle  The handle.
 * @param[in]     card    What it is.
 */
static void pn532_name(pn532_t *handle, pn532_card_t card)
{
    handle->data.card = card;
    handle->data.size = pn532_memory[card].size;
}

/*****************************************************************************************************/
/**
 * @brief The block a read or write is at, and what of it is meant.
 *
 * @param[in] handle  Handle with a job.
 * @return The piece.
 */
static pn532_piece_t pn532_piece(const pn532_t *handle)
{
    pn532_piece_t piece = { 0 };
    uint16_t      unit  = pn532_unit(handle);
    uint16_t      at    = handle->priv.address + handle->priv.done;
    uint16_t      left  = handle->priv.len - handle->priv.done;
    uint16_t      room  = unit;
    uint16_t      count;

    if (handle->priv.raw)
    {
        piece.block = (uint8_t)handle->priv.address;
    }
    else
    {
        piece.offset = (uint8_t)(at % unit);
        count        = at / unit;

        if (!pn532_is_classic(handle))
        {
            piece.block = (uint8_t)(PN532_FIRST_PAGE + count);

            /* An NTAG gives several pages at once. An Ultralight does too, but goes on from
               its first page at the end, or where a password begins, and does not say so. */
            if (pn532_reads_pages(handle))
            {
                room = PN532_BLOCK_SIZE;
            }
        }
        else
        {
            /* Every sector has one block that is not yours, and the first has one more. */
            count++;
            if (count < (PN532_SMALL_SECTORS * (PN532_SMALL_BLOCKS - 1U)))
            {
                piece.block = (uint8_t)(count + (count / (PN532_SMALL_BLOCKS - 1U)));
            }
            else
            {
                count      -= PN532_SMALL_SECTORS * (PN532_SMALL_BLOCKS - 1U);
                piece.block = (uint8_t)(PN532_LARGE_FROM + count +
                                        (count / (PN532_LARGE_BLOCKS - 1U)));
            }
        }
    }

    room     -= piece.offset;
    piece.len = (uint8_t)((left < room) ? left : room);

    return piece;
}

/*****************************************************************************************************/
/**
 * @brief How many pages a piece touches.
 *
 * @param[in] piece  The piece.
 * @return 1 to 4.
 */
static uint8_t pn532_pages(pn532_piece_t piece)
{
    return (uint8_t)((piece.offset + piece.len + PN532_PAGE_SIZE - 1U) / PN532_PAGE_SIZE);
}

/*****************************************************************************************************/
/**
 * @brief Can several pages be read at once?
 *
 * @param[in] handle  Handle with a job.
 * @return true for an NTAG, unless that has just failed.
 */
static bool pn532_reads_pages(const pn532_t *handle)
{
    /* The reader does not tell a no to that command from a bit that was lost. It does for the
       plain read, so the second try goes page by page. */
    return pn532_is_ntag(handle) && (handle->priv.job == (uint8_t)PN532_JOB_READ) &&
           !handle->priv.again;
}

/*****************************************************************************************************/
/**
 * @brief Is the card a MIFARE Classic, with blocks of 16 bytes and keys?
 *
 * @param[in] handle  The handle.
 * @return true for one of the three.
 */
static bool pn532_is_classic(const pn532_t *handle)
{
    return (handle->data.card >= PN532_CARD_MINI) && (handle->data.card <= PN532_CARD_CLASSIC_4K);
}

/*****************************************************************************************************/
/**
 * @brief Is the card an NTAG?
 *
 * @param[in] handle  The handle.
 * @return true for one of the three.
 */
static bool pn532_is_ntag(const pn532_t *handle)
{
    return (handle->data.card >= PN532_CARD_NTAG213) && (handle->data.card <= PN532_CARD_NTAG216);
}

/*****************************************************************************************************/
/**
 * @brief How many bytes the card writes at once.
 *
 * @param[in] handle  The handle.
 * @return 16, or 4.
 */
static uint8_t pn532_unit(const pn532_t *handle)
{
    return pn532_is_classic(handle) ? PN532_BLOCK_SIZE : PN532_PAGE_SIZE;
}

/*****************************************************************************************************/
/**
 * @brief The sector of a Classic that a block is in.
 *
 * @param[in] block  The block.
 * @return The sector.
 */
static uint8_t pn532_sector(uint8_t block)
{
    return (block < PN532_LARGE_FROM) ?
           (uint8_t)(block / PN532_SMALL_BLOCKS) :
           (uint8_t)(PN532_SMALL_SECTORS + ((block - PN532_LARGE_FROM) / PN532_LARGE_BLOCKS));
}

/*****************************************************************************************************/
/**
 * @brief Is a block of a Classic the one with the keys of its sector?
 *
 * @param[in] block  The block.
 * @return true for the last of a sector.
 */
static bool pn532_is_trailer(uint8_t block)
{
    uint8_t blocks = (block < PN532_LARGE_FROM) ? PN532_SMALL_BLOCKS : PN532_LARGE_BLOCKS;

    return (block % blocks) == (blocks - 1U);
}

/*****************************************************************************************************/
/**
 * @brief Do the access bits in the block with the keys fit together?
 *
 * @param[in] trailer  The 16 bytes of the block.
 * @return true when each of the three groups is there as it is, and inverted.
 */
static bool pn532_trailer_ok(const uint8_t *trailer)
{
    uint8_t first  = trailer[7] >> 4;
    uint8_t second = trailer[8] & 0x0FU;
    uint8_t third  = trailer[8] >> 4;

    return ((first ^ (trailer[6] & 0x0FU)) == 0x0FU) && ((second ^ (trailer[6] >> 4)) == 0x0FU) &&
           ((third ^ (trailer[7] & 0x0FU)) == 0x0FU);
}

/*****************************************************************************************************/
/**
 * @brief Send the command of a step to the reader.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[in]     step    The step.
 * @return PN532_ERR_NONE once it is on its way, or PN532_ERR_SPI.
 */
static pn532_err_t pn532_start(pn532_t *handle, pn532_step_t step)
{
    pn532_err_t   err                     = PN532_ERR_NONE;
    pn532_piece_t piece                   = pn532_piece(handle);
    uint8_t       frame[PN532_FRAME_SIZE] = { PN532_COMMAND_EXCHANGE, PN532_TARGET };
    const uint8_t *more                   = NULL;
    uint16_t      more_len                = 0U;
    uint8_t       len                     = 0U;
    uint8_t       at;

    handle->priv.step = (uint8_t)step;

    switch (step)
    {
        case PN532_STEP_SAM:
            /* 1 for no second chip behind the reader, and a time that is only for one. */
            frame[0] = PN532_COMMAND_SAM;
            frame[1] = 0x01U;
            frame[2] = 0x14U;
            frame[3] = 0x01U;
            len      = 4U;
            break;

        case PN532_STEP_INFO:
            frame[0] = PN532_COMMAND_INFO;
            len      = 1U;
            break;

        case PN532_STEP_RETRIES:
            /* The first two are for a link between two readers, as they come. */
            frame[0] = PN532_COMMAND_SETTING;
            frame[1] = PN532_SETTING_RETRIES;
            frame[2] = 0xFFU;
            frame[3] = 0x01U;
            frame[4] = PN532_RETRIES;
            len      = 5U;
            break;

        case PN532_STEP_OFF:
            frame[0] = PN532_COMMAND_SETTING;
            frame[1] = PN532_SETTING_FIELD;
            frame[2] = 0U;
            len      = 3U;
            break;

        case PN532_STEP_CHECK:
            /* A card that has said nothing yet, or whose last answer has arrived, says that it
               is there. The reader gives a card of type B the number 1. */
            frame[0] = PN532_COMMAND_THROUGH;
            frame[1] = (handle->data.card == PN532_CARD_B) ? PN532_CARD_AGAIN_B : PN532_CARD_AGAIN;
            frame[2] = PN532_TARGET;
            len      = (handle->data.card == PN532_CARD_B) ? 3U : 2U;
            break;

        case PN532_STEP_CALL:
        case PN532_STEP_LIST_A:
        case PN532_STEP_LIST_B:
        case PN532_STEP_LIST_F:
            /* One card, of the type that follows. */
            frame[0] = PN532_COMMAND_LIST;
            frame[1] = 1U;

            if ((step == PN532_STEP_LIST_F) ||
                ((step == PN532_STEP_CALL) && (handle->data.card == PN532_CARD_FELICA)))
            {
                /* The FeliCa's own call, to every system, in the first time slot. */
                frame[2] = PN532_TYPE_FELICA;
                frame[3] = 0x00U;
                frame[4] = 0xFFU;
                frame[5] = 0xFFU;
                frame[6] = 0x01U;
                frame[7] = 0x00U;
                len      = 8U;
            }
            else if (step == PN532_STEP_LIST_B)
            {
                /* Of every application. */
                frame[2] = PN532_TYPE_B;
                frame[3] = 0x00U;
                len      = 4U;
            }
            else
            {
                frame[2] = PN532_TYPE_A;
                len      = 3U;

                if (step == PN532_STEP_CALL)
                {
                    for (at = 0U; (at + PN532_LAST_SIZE) < handle->data.uid_len;
                         at += PN532_PART_SIZE)
                    {
                        frame[len] = PN532_PART;
                        (void)memcpy(&frame[len + 1U], &handle->data.uid[at], PN532_PART_SIZE);
                        len += 1U + PN532_PART_SIZE;
                    }

                    (void)memcpy(&frame[len], &handle->data.uid[at], PN532_LAST_SIZE);
                    len += PN532_LAST_SIZE;
                }
            }
            break;

        case PN532_STEP_VERSION:
            frame[0] = PN532_COMMAND_THROUGH;
            frame[1] = PN532_CARD_VERSION;
            len      = 2U;
            break;

        case PN532_STEP_KEY:
            /* With the last 4 bytes of the number. */
            frame[2] = (uint8_t)handle->priv.key_type;
            frame[3] = piece.block;
            (void)memcpy(&frame[4], handle->priv.key, PN532_KEY_SIZE);
            (void)memcpy(&frame[4U + PN532_KEY_SIZE],
                         &handle->data.uid[handle->data.uid_len - PN532_LAST_SIZE],
                         PN532_LAST_SIZE);
            len = 4U + PN532_KEY_SIZE + PN532_LAST_SIZE;
            break;

        case PN532_STEP_PASSWORD:
            frame[0] = PN532_COMMAND_THROUGH;
            frame[1] = PN532_CARD_PASSWORD;
            (void)memcpy(&frame[2], handle->priv.password, PN532_PASSWORD_SIZE);
            len = 2U + PN532_PASSWORD_SIZE;
            break;

        case PN532_STEP_READ:
            if (pn532_reads_pages(handle))
            {
                frame[0] = PN532_COMMAND_THROUGH;
                frame[1] = PN532_CARD_READ_PAGES;
                frame[2] = piece.block;
                frame[3] = piece.block + pn532_pages(piece) - 1U;
            }
            else
            {
                frame[2] = PN532_CARD_READ;
                frame[3] = piece.block;
            }
            len = 4U;
            break;

        case PN532_STEP_BLOCK:
        case PN532_STEP_PAGE:
            /* What the card held is there already, when this is less than all of it. */
            (void)memcpy(&handle->priv.block[piece.offset],
                         &handle->priv.source[handle->priv.done], piece.len);
            frame[2] = (step == PN532_STEP_BLOCK) ? PN532_CARD_WRITE : PN532_CARD_WRITE_PAGE;
            frame[3] = piece.block;
            (void)memcpy(&frame[4], handle->priv.block, pn532_unit(handle));
            len = 4U + pn532_unit(handle);
            break;

        case PN532_STEP_EXCHANGE:
            more     = handle->priv.source;
            more_len = handle->priv.len;
            len      = 2U;
            break;

        case PN532_STEP_REST:
        case PN532_STEP_IDLE:
        default:
            /* Nothing to say. */
            break;
    }

    if (len > 0U)
    {
        err = pn532_send(handle, frame, len, more, more_len);
    }

    handle->priv.start = HAL_GetTick();

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Send one frame.
 *
 * @param[in,out] handle    Handle with a job.
 * @param[in]     data      The command, and what belongs to it.
 * @param[in]     len       How many bytes.
 * @param[in]     more      What comes after them, or NULL.
 * @param[in]     more_len  How many bytes that is.
 * @return PN532_ERR_NONE, or PN532_ERR_SPI.
 */
static pn532_err_t pn532_send(pn532_t *handle, const uint8_t *data, uint8_t len,
                              const uint8_t *more, uint16_t more_len)
{
    pn532_err_t err;
    uint8_t     head[10] = { PN532_SPI_WRITE, 0x00U, 0x00U, 0xFFU };
    uint8_t     tail[2]  = { 0 };
    uint16_t    total    = 1U + len + more_len;
    uint8_t     high     = (uint8_t)(total >> 8);
    uint8_t     low      = (uint8_t)(total & 0xFFU);
    uint8_t     sum      = PN532_TO_READER;
    uint8_t     count    = 4U;
    uint16_t    i;

    if (high != 0U)
    {
        head[4] = PN532_LONG;
        head[5] = PN532_LONG;
        head[6] = high;
        count   = 7U;
    }

    head[count]      = low;
    head[count + 1U] = (uint8_t)(0U - high - low);
    head[count + 2U] = PN532_TO_READER;

    for (i = 0U; i < len; i++)
    {
        sum += data[i];
    }

    for (i = 0U; i < more_len; i++)
    {
        sum += more[i];
    }

    tail[0] = (uint8_t)(0U - sum);

    handle->priv.code  = data[0] + 1U;
    handle->priv.taken = false;

    pn532_select(handle, true);

    if (handle->priv.step == (uint8_t)PN532_STEP_SAM)
    {
        osal_delay_ms(PN532_WAKE_MS);
    }

    err = pn532_move(handle, head, NULL, count + 3U);

    if (err == PN532_ERR_NONE)
    {
        err = pn532_move(handle, data, NULL, len);
    }

    if (err == PN532_ERR_NONE)
    {
        err = pn532_move(handle, more, NULL, more_len);
    }

    if (err == PN532_ERR_NONE)
    {
        err = pn532_move(handle, tail, NULL, sizeof(tail));
    }

    pn532_select(handle, false);

    return err;
}

/*****************************************************************************************************/
/**
 * @brief See if the reader has answered.
 *
 * @param[in,out] handle  Handle with a job.
 * @param[out]    answer  The answer, all zeros before.
 * @return PN532_ERR_NONE with the answer, PN532_ERR_BUSY while there is none, or what went wrong.
 */
static pn532_err_t pn532_receive(pn532_t *handle, pn532_answer_t *answer)
{
    pn532_err_t err;
    uint8_t     status[2] = { PN532_SPI_STATUS };
    uint32_t    limit     = PN532_TAKEN_MS;

    /* Taken before the question, so an answer that is there counts, however late this is. */
    uint32_t    elapsed   = HAL_GetTick() - handle->priv.start;

    pn532_select(handle, true);
    err = pn532_move(handle, status, status, sizeof(status));
    pn532_select(handle, false);

    if (err == PN532_ERR_NONE)
    {
        err = ((status[1] & PN532_READY) != 0U) ? pn532_frame(handle, answer) : PN532_ERR_BUSY;
    }

    if ((err == PN532_ERR_NONE) && (!handle->priv.taken || (answer->code != handle->priv.code)))
    {
        /* The answer follows. An old one, from before this command, is no answer to it. */
        err = PN532_ERR_BUSY;

        if (answer->code == PN532_TAKEN)
        {
            handle->priv.taken = true;
            handle->priv.start = HAL_GetTick();
            elapsed            = 0U;
        }
    }

    if (handle->priv.taken)
    {
        limit = (handle->priv.step == (uint8_t)PN532_STEP_EXCHANGE) ? PN532_EXCHANGE_MS :
                                                                      PN532_STEP_MS;
    }

    if ((err == PN532_ERR_BUSY) && (elapsed > limit))
    {
        err = handle->priv.taken ? PN532_ERR_TIMEOUT : PN532_ERR_NO_DEVICE;
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Read one frame.
 *
 * @param[in]  handle  Handle with a job.
 * @param[out] answer  What is in it.
 * @return PN532_ERR_NONE, PN532_ERR_BUSY when there is no frame, PN532_ERR_NO_DEVICE for one that
 *         is not right, or PN532_ERR_SPI.
 */
static pn532_err_t pn532_frame(const pn532_t *handle, pn532_answer_t *answer)
{
    static const uint8_t begin[3] = { 0x00U, 0x00U, 0xFFU };

    pn532_err_t err;
    uint8_t     head[7] = { PN532_SPI_READ };

    pn532_select(handle, true);
    err = pn532_move(handle, head, head, sizeof(head));

    if (err != PN532_ERR_NONE)
    {
        /* It is over. */
    }
    else if (memcmp(&head[1], begin, sizeof(begin)) != 0)
    {
        /* As when nothing is there: a line that lies high says that it is ready too. */
        err = PN532_ERR_BUSY;
    }
    else if ((head[4] == 0x00U) && (head[5] == 0xFFU))
    {
        answer->code = PN532_TAKEN;
    }
    else
    {
        err = pn532_body(handle, head, answer);
    }

    pn532_select(handle, false);

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Read what is in a frame, and check it.
 *
 * @param[in]  handle  Handle with a job, and the reader selected.
 * @param[in]  head    What was read of it: the length is in bytes 4 and 5.
 * @param[out] answer  What is in it.
 * @return PN532_ERR_NONE, PN532_ERR_NO_DEVICE for one that is not right, or PN532_ERR_SPI.
 */
static pn532_err_t pn532_body(const pn532_t *handle, const uint8_t *head, pn532_answer_t *answer)
{
    pn532_err_t err = PN532_ERR_NONE;
    uint8_t     bytes[PN532_CHUNK_SIZE];
    uint16_t    len = head[4];
    uint8_t     sum = head[4] + head[5];
    uint8_t     tag = head[6];
    uint16_t    at;
    uint16_t    left;
    uint16_t    index;
    uint8_t     count;
    uint8_t     i;

    if ((head[4] == PN532_LONG) && (head[5] == PN532_LONG))
    {
        /* The real length, its check byte, and what comes after them in every frame. */
        err = pn532_move(handle, NULL, bytes, 3U);
        len = (uint16_t)(((uint16_t)head[6] << 8) | bytes[0]);
        sum = head[6] + bytes[0] + bytes[1];
        tag = bytes[2];
    }

    /* The shortest has the number of a command, after the tag. */
    if ((err == PN532_ERR_NONE) &&
        ((sum != 0U) || (tag != PN532_FROM_READER) || (len < 2U) || (len > PN532_LONGEST)))
    {
        err = PN532_ERR_NO_DEVICE;
    }

    /* Of the length the tag was read. A check byte and a 0 come after it. */
    sum = tag;

    for (at = 1U; (err == PN532_ERR_NONE) && (at < (len + 2U)); at += count)
    {
        left  = len + 2U - at;
        count = (left < PN532_CHUNK_SIZE) ? (uint8_t)left : PN532_CHUNK_SIZE;
        err   = pn532_move(handle, NULL, bytes, count);

        for (i = 0U; (err == PN532_ERR_NONE) && (i < count); i++)
        {
            index = at + i;

            if (index <= len)
            {
                sum += bytes[i];
            }

            if (index == 1U)
            {
                answer->code = bytes[i];
            }
            else if (index < len)
            {
                if ((index - 2U) < sizeof(answer->data))
                {
                    answer->data[index - 2U] = bytes[i];
                }

                /* What the card said begins after the first byte, and goes to the caller. */
                if ((handle->priv.step == (uint8_t)PN532_STEP_EXCHANGE) && (index > 2U) &&
                    ((index - 3U) < handle->priv.room))
                {
                    handle->priv.target[index - 3U] = bytes[i];
                }
            }
            else
            {
                /* The check byte, and the end. */
            }
        }
    }

    if ((err == PN532_ERR_NONE) && (sum != 0U))
    {
        err = PN532_ERR_NO_DEVICE;
    }

    answer->len = len - 2U;

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Drive the chip select.
 *
 * @param[in] handle  The handle.
 * @param[in] on      true for the reader to listen.
 */
static void pn532_select(const pn532_t *handle, bool on)
{
    HAL_GPIO_WritePin(handle->priv.cs_port, handle->priv.cs_pin,
                      on ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

/*****************************************************************************************************/
/**
 * @brief Send and receive some bytes of a transfer.
 *
 * @param[in]  handle  The handle.
 * @param[in]  out     The bytes to send, or NULL for zeros.
 * @param[out] in      Where those that come back go, or NULL. It may be out as well.
 * @param[in]  len     How many.
 * @return PN532_ERR_NONE, or PN532_ERR_SPI.
 */
static pn532_err_t pn532_move(const pn532_t *handle, const uint8_t *out, uint8_t *in, uint16_t len)
{
    pn532_err_t err = PN532_ERR_NONE;
    uint8_t     tx[PN532_CHUNK_SIZE];
    uint8_t     rx[PN532_CHUNK_SIZE];
    uint16_t    at;
    uint16_t    left;
    uint8_t     count;
    uint8_t     i;

    for (at = 0U; (err == PN532_ERR_NONE) && (at < len); at += count)
    {
        left  = len - at;
        count = (left < PN532_CHUNK_SIZE) ? (uint8_t)left : PN532_CHUNK_SIZE;

        for (i = 0U; i < count; i++)
        {
            tx[i] = (out != NULL) ? pn532_turn(handle, out[at + i]) : 0U;
        }

        if (HAL_SPI_TransmitReceive(handle->priv.hspi, tx, rx, count, PN532_SPI_TIMEOUT_MS) !=
            HAL_OK)
        {
            err = PN532_ERR_SPI;
        }

        for (i = 0U; (in != NULL) && (err == PN532_ERR_NONE) && (i < count); i++)
        {
            in[at + i] = pn532_turn(handle, rx[i]);
        }
    }

    return err;
}

/*****************************************************************************************************/
/**
 * @brief Turn a byte round, bit 0 for bit 7, where the SPI does not.
 *
 * @param[in] handle  The handle.
 * @param[in] value   The byte.
 * @return The same byte for the wire, or from it.
 */
static uint8_t pn532_turn(const pn532_t *handle, uint8_t value)
{
    uint8_t turned = value;

    /* The reader wants the lowest bit first, and nearly every other chip the highest. So this
       is what lets them share an SPI. */
    if (handle->priv.hspi->Init.FirstBit == SPI_FIRSTBIT_MSB)
    {
        turned = (uint8_t)((turned >> 4) | (turned << 4));
        turned = (uint8_t)(((turned & 0xCCU) >> 2) | ((turned & 0x33U) << 2));
        turned = (uint8_t)(((turned & 0xAAU) >> 1) | ((turned & 0x55U) << 1));
    }

    return turned;
}
