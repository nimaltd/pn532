/**
 * @file        pn532.h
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

#ifndef PN532_H
#define PN532_H

/*
 * ****************************************************************************************************
 * Includes
 * ****************************************************************************************************
*/

#include <stdbool.h>
#include <stdint.h>

#include "main.h"
#include "pn532_version.h"

#ifdef __cplusplus
extern "C"
{
#endif

/*
 * ****************************************************************************************************
 * Macros
 * ****************************************************************************************************
*/

#define PN532_UID_SIZE          10U  /**< Room for the longest number a card has.            */
#define PN532_KEY_SIZE          6U   /**< Bytes in a key of a MIFARE Classic.                */
#define PN532_PASSWORD_SIZE     4U   /**< Bytes in the password of an NTAG.                  */
#define PN532_BLOCK_SIZE        16U  /**< The largest block: 16 bytes on a Classic, else 4.  */
#define PN532_EXCHANGE_SIZE     262U /**< The longest command, and the longest answer.       */

/*
 * ****************************************************************************************************
 * Types
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief What a call returns.
 */
typedef enum
{
    PN532_ERR_NONE      = 0, /**< Done, or a job was started.                                  */
    PN532_ERR_INVALID   = 1, /**< No init, an SPI set up wrong, or a value out of range.       */
    PN532_ERR_BUSY      = 2, /**< A job runs.                                                  */
    PN532_ERR_SPI       = 3, /**< The HAL refused or timed out a transfer.                     */
    PN532_ERR_NO_DEVICE = 4, /**< The reader does not answer, or not as one.                   */
    PN532_ERR_NO_CARD   = 5, /**< No new card, or the card was taken away.                     */
    PN532_ERR_CARD      = 6, /**< The card's answer came with a bit wrong. Try again.          */
    PN532_ERR_KEY       = 7, /**< The card did not take the key or the password.               */
    PN532_ERR_REFUSED   = 8, /**< The card does not let this block be read or written.         */
    PN532_ERR_TIMEOUT   = 9, /**< The reader took a command and did not come to an end.        */

} pn532_err_t;

/*****************************************************************************************************/
/**
 * @brief What a card is.
 */
typedef enum
{
    PN532_CARD_OTHER      = 0,  /**< Of type A, and only its number can be read.                 */
    PN532_CARD_MINI       = 1,  /**< MIFARE Classic Mini, 224 bytes.                             */
    PN532_CARD_CLASSIC_1K = 2,  /**< MIFARE Classic 1K, 752 bytes.                               */
    PN532_CARD_CLASSIC_4K = 3,  /**< MIFARE Classic 4K, 3440 bytes.                              */
    PN532_CARD_ULTRALIGHT = 4,  /**< MIFARE Ultralight, 48 bytes.                                */
    PN532_CARD_NTAG213    = 5,  /**< NTAG213, 144 bytes.                                         */
    PN532_CARD_NTAG215    = 6,  /**< NTAG215, 504 bytes.                                         */
    PN532_CARD_NTAG216    = 7,  /**< NTAG216, 888 bytes.                                         */
    PN532_CARD_APDU       = 8,  /**< Type A that takes commands: DESFire, a bank card, a phone.  */
    PN532_CARD_B          = 9,  /**< Type B, which takes commands: some identity cards.          */
    PN532_CARD_FELICA     = 10, /**< FeliCa, which takes commands of its own.                    */

} pn532_card_t;

/*****************************************************************************************************/
/**
 * @brief Which of a sector's two keys. The values are the card's own commands.
 */
typedef enum
{
    PN532_KEY_A = 0x60, /**< Key A. */
    PN532_KEY_B = 0x61, /**< Key B. */

} pn532_key_t;

/*****************************************************************************************************/
/**
 * @brief The card that was found last.
 */
typedef struct
{
    uint8_t      uid[PN532_UID_SIZE]; /**< Its number.                                         */
    uint8_t      uid_len;             /**< How many bytes that is: 4, 7, 8 or 10.              */
    uint8_t      sak;                 /**< The byte by which a card of type A says what it is. */
    pn532_card_t card;                /**< What it is.                                         */
    uint16_t     size;                /**< The bytes pn532_read() and pn532_write() reach.     */
    uint16_t     answer_len;          /**< How long the answer to pn532_exchange() was.        */

} pn532_data_t;

/*****************************************************************************************************/
/**
 * @brief What is known of the reader.
 */
typedef struct
{
    uint8_t version;  /**< The version of its firmware, 1. */
    uint8_t revision; /**< And the revision, 6.            */

} pn532_info_t;

/*****************************************************************************************************/
/**
 * @brief What the library keeps for itself. Not yours to read or to change.
 */
typedef struct
{
    SPI_HandleTypeDef *hspi;                         /**< The SPI. NULL until pn532_init() works.  */
    GPIO_TypeDef      *cs_port;                      /**< The port of the chip select pin.         */
    const uint8_t     *source;                       /**< The caller's bytes to write or to send.  */
    uint8_t           *target;                       /**< Where the bytes that come back go.       */
    uint32_t          start;                         /**< HAL_GetTick() when the step began.       */
    uint32_t          wake;                          /**< HAL_GetTick() when it was first woken.   */
    uint16_t          cs_pin;                        /**< The chip select pin, a GPIO_PIN_ value.  */
    uint16_t          address;                       /**< Where the job begins, or its block.      */
    uint16_t          len;                           /**< The bytes it is about.                   */
    uint16_t          done;                          /**< How many of them are done.               */
    uint16_t          room;                          /**< The longest answer that target takes.    */
    pn532_err_t       result;                        /**< How the last job ended.                  */
    pn532_err_t       trouble;                       /**< What the card did not do, or NONE.       */
    pn532_key_t       key_type;                      /**< Which key it is.                         */
    uint8_t           key[PN532_KEY_SIZE];           /**< The key for a Classic.                   */
    uint8_t           password[PN532_PASSWORD_SIZE]; /**< The password for an NTAG.                */
    bool              has_password;                  /**< There is one.                            */
    bool              raw;                           /**< The job is about one block, by number.   */
    bool              loaded;                        /**< block has what the card holds.           */
    bool              taken;                         /**< The reader has taken the command.        */
    bool              found;                         /**< The job has found a new card.            */
    bool              again;                         /**< This is the second try.                  */
    uint8_t           job;                           /**< What the job is.                         */
    uint8_t           step;                          /**< What it is doing.                        */
    uint8_t           before;                        /**< The step that has to come first, or 0.   */
    uint8_t           link;                          /**< Where the card is with the reader.       */
    uint8_t           sector;                        /**< The sector that is open.                 */
    uint8_t           code;                          /**< The command that the answer is due to.   */
    uint8_t           block[PN532_BLOCK_SIZE];       /**< The block on its way to the card.        */

} pn532_priv_t;

/*****************************************************************************************************/
/**
 * @brief One reader. Declare one for each and hand it to pn532_init().
 */
typedef struct
{
    pn532_data_t data; /**< The card, for you to read. */
    pn532_info_t info; /**< The reader.                */
    pn532_priv_t priv; /**< The library's own.         */

} pn532_t;

/*
 * ****************************************************************************************************
 * Public function prototypes
 * ****************************************************************************************************
*/

/*****************************************************************************************************/
/**
 * @brief Set up one reader, and check that it answers.
 */
pn532_err_t pn532_init(pn532_t *handle, SPI_HandleTypeDef *hspi, GPIO_TypeDef *cs_port,
                       uint16_t cs_pin);

/*****************************************************************************************************/
/**
 * @brief Set the key for MIFARE Classic cards. After pn532_init() it is key A as cards come, all 0xFF.
 */
pn532_err_t pn532_set_key(pn532_t *handle, pn532_key_t type, const uint8_t key[PN532_KEY_SIZE]);

/*****************************************************************************************************/
/**
 * @brief Set the password for NTAG cards that have one, or NULL for none.
 */
pn532_err_t pn532_set_password(pn532_t *handle, const uint8_t password[PN532_PASSWORD_SIZE]);

/*****************************************************************************************************/
/**
 * @brief Look once for a card that was not there before.
 */
pn532_err_t pn532_find(pn532_t *handle);

/*****************************************************************************************************/
/**
 * @brief Read from the card's own memory. Address 0 is the first byte that is yours.
 */
pn532_err_t pn532_read(pn532_t *handle, uint16_t address, void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief Write to the card's own memory. Address 0 is the first byte that is yours.
 */
pn532_err_t pn532_write(pn532_t *handle, uint16_t address, const void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief Read one block by the card's own number for it: 16 bytes on a Classic, else 4.
 */
pn532_err_t pn532_read_block(pn532_t *handle, uint8_t block, uint8_t data[PN532_BLOCK_SIZE]);

/*****************************************************************************************************/
/**
 * @brief Write one block by the card's own number for it: 16 bytes on a Classic, else 4.
 */
pn532_err_t pn532_write_block(pn532_t *handle, uint8_t block, const uint8_t *data);

/*****************************************************************************************************/
/**
 * @brief Send a command to a card that takes them, and get its answer.
 */
pn532_err_t pn532_exchange(pn532_t *handle, const void *command, uint16_t len, void *answer,
                           uint16_t size);

/*****************************************************************************************************/
/**
 * @brief pn532_find() as a job. Returns at once, and pn532_process() moves it on.
 */
pn532_err_t pn532_find_nb(pn532_t *handle);

/*****************************************************************************************************/
/**
 * @brief pn532_read() as a job. Returns at once, and pn532_process() moves it on.
 */
pn532_err_t pn532_read_nb(pn532_t *handle, uint16_t address, void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief pn532_write() as a job. Returns at once, and pn532_process() moves it on.
 */
pn532_err_t pn532_write_nb(pn532_t *handle, uint16_t address, const void *data, uint16_t len);

/*****************************************************************************************************/
/**
 * @brief pn532_read_block() as a job. Returns at once, and pn532_process() moves it on.
 */
pn532_err_t pn532_read_block_nb(pn532_t *handle, uint8_t block, uint8_t data[PN532_BLOCK_SIZE]);

/*****************************************************************************************************/
/**
 * @brief pn532_write_block() as a job. Returns at once, and pn532_process() moves it on.
 */
pn532_err_t pn532_write_block_nb(pn532_t *handle, uint8_t block, const uint8_t *data);

/*****************************************************************************************************/
/**
 * @brief pn532_exchange() as a job. Returns at once, and pn532_process() moves it on.
 */
pn532_err_t pn532_exchange_nb(pn532_t *handle, const void *command, uint16_t len, void *answer,
                              uint16_t size);

/*****************************************************************************************************/
/**
 * @brief Move the job on, and say how it goes: PN532_ERR_BUSY while it runs, then how it ended.
 */
pn532_err_t pn532_process(pn532_t *handle);

#ifdef __cplusplus
}
#endif

#endif /* PN532_H */
