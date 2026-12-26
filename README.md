# 📶 pn532

[![CI](https://github.com/nimaltd/pn532/actions/workflows/ci.yml/badge.svg)](https://github.com/nimaltd/pn532/actions/workflows/ci.yml)
[![Stars](https://img.shields.io/github/stars/nimaltd/pn532?style=social)](https://github.com/nimaltd/pn532)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](LICENSE.md)

A driver for the PN532 card reader, on the red boards, written in C for the STM32 HAL.

It finds RFID and NFC cards of type A, type B and FeliCa, tells what they are, reads and writes their memory, and talks to bank cards, phones and identity cards in their own commands. It works over SPI, on any STM32 family, bare metal or with FreeRTOS or ThreadX.

---

## ✨ What you get

- `pn532_find()` gives each card once, with its number and its kind. A card that stays on the reader is not reported again, not even a phone, which has another number each time it is called
- `pn532_read()` and `pn532_write()` see a card as one row of bytes from address 0. Blocks, sectors, pages and keys are the library's work, and the same two lines work on every card with a memory
- `pn532_exchange()` sends a command to a card that takes them, and gives its answer, up to 262 bytes each way
- A write can never hit the blocks with a card's keys, and changes no byte that you did not name
- Keys for MIFARE Classic cards, and passwords for NTAG cards
- What is lost on the air is tried again, and a wrong key, a card that was taken away and a card that says no are three errors, not one
- Every call also as a job that never waits, for a main loop with other work
- No configuration file. There is nothing to set
- Small: 4 KB of flash on a Cortex-M0, and 96 bytes of RAM for each reader
- Unit tested on every commit, against a reader and cards of the tests' own

### The cards

| Card | How it is sold | What you can do |
|---|---|---|
| MIFARE Classic 1K | White cards and blue key fobs | 752 bytes for you |
| MIFARE Classic 4K | White cards | 3440 bytes |
| MIFARE Classic Mini | Rare | 224 bytes |
| MIFARE Ultralight | Paper tickets | 48 bytes |
| NTAG213, NTAG215, NTAG216 | NFC stickers and tags, for phones too | 144, 504, 888 bytes |
| ISO 14443-4 type A | DESFire, bank cards, phones | Its number, and its own commands |
| ISO 14443-4 type B | Some identity cards and passports | Its number, and its own commands |
| FeliCa | Transport cards of Japan, NFC Type 3 tags | Its number, and its own commands |
| Every other card of ISO 14443 A | | Its number only |

The 125 kHz cards and those of ISO 15693 are for other readers.

[rc522](https://github.com/nimaltd/rc522) is the same library for the cheaper RC522, with the same calls. That chip does the cards of type A, and no commands.

---

## 📁 Layout

```
src/    pn532.h, pn532.c, pn532_version.h
test/   host unit tests, run on a PC
```

Installed into a project, the code keeps its `src/` folder, with the README, changelog and licence files around it. There is no `test/`: the section below about the tests refers to this repository, not to an installed copy.

`pn532_version.h` is for code that needs to know the version: `#if PN532_VERSION >= PN532_VERSION_OF(1, 0, 0)`, or `PN532_VERSION_STRING` to print it.

---

## ⚙️ Installing it

[libNIMA](https://github.com/nimaltd/libNIMA) copies the library into your project and adds it to your CMake, STM32CubeIDE, Keil, IAR or Makefile project for you. Your project file is backed up first.

Get it once per machine from [its releases page](https://github.com/nimaltd/libNIMA/releases/latest): the installer for Windows, macOS or Linux, which puts the `libnima` command on your PATH as well.

Then, from the root of your STM32 project:

```bash
libnima nimaltd/pn532
```

pn532 waits through [osal](https://github.com/nimaltd/osal), so libNIMA puts that in first, and asks for its folder like any library. If it is in your project already, it is kept, and nothing is asked.

### From a downloaded zip

Downloaded this repository with **Code**, **Download ZIP**? Give libNIMA the zip in place of `nimaltd/pn532`, with no need to unpack it:

```bash
libnima D:/Downloads/pn532-main.zip
```

Only the files the library needs are copied into your project, and the zip is left alone. An unpacked folder works the same way. On a machine with no internet, give it osal's as well, so it does not try to fetch it: `libnima D:/Downloads/pn532-main.zip D:/Downloads/osal-main.zip`. [libNIMA's README](https://github.com/nimaltd/libNIMA#using-it) has every option, and how to install on a machine with no internet at all.

### Updating, and pinning a version

Run the same command again, and the code is replaced. osal is updated only when pn532 needs a newer one, and your setting in `osal_config.h` is kept.

By default you get the newest code on `main`. To hold a project on one version, add `--ref` with a commit:

```bash
libnima nimaltd/pn532 --ref 8862860
```

### Or copy the files in by hand

1. Copy `src/pn532.h` and `src/pn532_version.h` into your project's `Core/Inc`
2. Copy `src/pn532.c` into your project's `Core/Src`
3. Copy every header in the `src` folder of [osal](https://github.com/nimaltd/osal) into `Core/Inc`

### Or add the whole repository to a CMake build

If you keep this repository as a submodule rather than installing it:

```cmake
add_subdirectory(osal)     # pn532 needs it, and links it for you
add_subdirectory(pn532)
target_link_libraries(${CMAKE_PROJECT_NAME} nimaltd::pn532)
```

`target_link_libraries` has no `PRIVATE` on purpose. CubeMX links your application without one, and CMake refuses to mix the two forms on one target. The RTOS setting comes from `osal/src/osal_config.h`, beside `osal.h`.

The target is INTERFACE, the same kind `libnima` writes: the sources compile as part of your own target, so they find `main.h` and the HAL with your include paths and defines.

---

## 🔌 Wiring and CubeMX

The PN532 speaks SPI, I2C or UART, and two small switches on the board say which. **Set them to SPI**, on the red boards 1 at OFF and 2 at ON, before the power comes on. The table is printed beside them.

| Reader pin | Goes to |
|---|---|
| VCC | What the board asks for. The red ones take 3.3 V to 5 V |
| GND | Ground |
| SS | Any free pin, the chip select |
| SCK | SPI SCK |
| MOSI | SPI MOSI |
| MISO | SPI MISO |
| IRQ, RSTO | Nothing |

In CubeMX:

1. **SPI**, Full-Duplex Master, Motorola, **8 Bits**, **CPOL Low** and **CPHA 1 Edge**, NSS by software. MSB First, as most other chips want it, or LSB First: the library takes both
2. The prescaler so that the baud rate is 5 MBits/s or less. With wires of 20 cm, start at 1
3. A **GPIO_Output** for the chip select, output level **High**, with the label `PN532_CS`
4. On an H5, H7, U5 or another family that has it: **Master Keep Io State** at Enable, so that SCK does not float between two transfers

No interrupt, no DMA and no timer is needed. Other chips can share the SPI, each with a chip select pin of its own.

---

## 🚀 Getting started

```c
#include "pn532.h"

pn532_t reader;

int main(void)
{
    /* ... HAL init, MX_GPIO_Init(), MX_SPI1_Init() ... */

    pn532_init(&reader, &hspi1, PN532_CS_GPIO_Port, PN532_CS_Pin);

    while (1)
    {
        if (pn532_find(&reader) == PN532_ERR_NONE)
        {
            show(reader.data.uid, reader.data.uid_len);
        }

        HAL_Delay(50);
    }
}
```

Every call returns `PN532_ERR_NONE` when it worked, which is 0. So check for it by name: `if (pn532_find(...))` would mean "if it failed".

`pn532_find()` looks once and returns: `PN532_ERR_NO_CARD` when nothing new is there. Without a card it calls for each of the three types three times, which takes some tens of milliseconds. A card is found once, and again after a call that did not see it, so it has to leave the reader first.

The reader works with one card at a time. Of two that lie on it together, the second is found when the first was taken away.

What it found is in `reader.data`:

| Member | Is |
|---|---|
| `uid`, `uid_len` | The card's number: 4, 7 or 10 bytes, 4 for type B, 8 for a FeliCa |
| `card` | What it is: `PN532_CARD_CLASSIC_1K`, `PN532_CARD_NTAG213` and so on, `PN532_CARD_APDU` for one of type A that takes commands, `PN532_CARD_B`, `PN532_CARD_FELICA`, or `PN532_CARD_OTHER` |
| `size` | The bytes `pn532_read()` and `pn532_write()` reach, 0 for a card without such a memory |

> **A card's number is no secret.** Anyone who has held the card can read it, and cards that take any number are cheap. For a door, put a key of your own on the card and something only you know behind it. A MIFARE Classic's key can be broken too, by someone with the card and a computer. A phone gives another number each time.

### Reading and writing

Address 0 is the first byte that is yours, and the last is `reader.data.size - 1`:

```c
typedef struct
{
    uint32_t number;
    uint32_t credit;

} ticket_t;

ticket_t ticket = { .number = 1234, .credit = 2500 };

pn532_write(&reader, 0, &ticket, sizeof(ticket));
pn532_read(&reader, 0, &ticket, sizeof(ticket));
```

This is the same for each kind of card that has a `size`. A length that is no whole block is fine: the library reads the rest of the block first, and writes it back as it was.

A write goes block by block. If the card is pulled away in the middle, some blocks are new and some are not, so put a check sum over what matters.

After any error the next call wakes the card up again by itself. After `PN532_ERR_NO_CARD` it is gone, and `pn532_find()` has to find it first.

A Classic is good for 200 000 writes to a block, an NTAG for 100 000 to a page, and an Ultralight for 10 000.

### Keys

Each sector of a MIFARE Classic opens with one of two keys. A new card has six bytes of `0xFF` for both, and so has the library after `pn532_init()`. For other cards:

```c
static const uint8_t key[PN532_KEY_SIZE] = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6 };

pn532_set_key(&reader, PN532_KEY_A, key);
```

It is used from the next read or write on, for every sector, until you set another. With a wrong one they return `PN532_ERR_KEY`.

To put a key of your own on a card, write the block that holds it, the last of its sector:

```c
static const uint8_t trailer[PN532_BLOCK_SIZE] = {
    0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6,     /* key A                       */
    0xFF, 0x07, 0x80, 0x00,                 /* who may do what, as it came */
    0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,     /* key B                       */
};

pn532_write_block(&reader, 7, trailer);     /* sector 1: blocks 4 to 7     */
```

**Write the keys down first.** A sector whose key is lost stays closed for ever. The four bytes in the middle say what each key may do, and the card's datasheet has the table for them. As they came, key A may do everything and key B nothing. The library refuses a set that does not fit together, which would close the sector for ever too. It cannot know if one that does fit is what you want.

### Passwords

An NTAG has no keys, and everyone can write to it as it comes. It can have a password of 4 bytes from some page on. For a card that has one:

```c
static const uint8_t password[PN532_PASSWORD_SIZE] = { 0x12, 0x34, 0x56, 0x78 };

pn532_set_password(&reader, password);
```

It is given to every NTAG that is read or written after that, until `pn532_set_password(&reader, NULL)`. A card without one of its own has four bytes of `0xFF`, and says `PN532_ERR_KEY` to any other, so set it only for cards that have it.

Some cards are set to close for ever after a few wrong passwords (`AUTHLIM` in the datasheet). Do not try them out.

The password goes on a card with `pn532_write_block()`, into its last pages. The datasheet says which, as they are not the same on the three.

### Blocks by their number

`pn532_read_block()` and `pn532_write_block()` take the card's own number for a block, for what the other two keep away from: keys, passwords, lock bits. On a Classic a block has 16 bytes, on the others 4, where it is called a page.

| Card | Blocks | Yours |
|---|---|---|
| Mini, 1K, 4K | 20, 64, 256 | All but block 0, which is the maker's, and the last of each sector |
| Ultralight | 16 | 4 to 15 |
| NTAG213, 215, 216 | 45, 135, 231 | 4 to 39, 4 to 129, 4 to 225 |

A sector is 4 blocks, and 16 from block 128 on. Pages 2 and 3 of the small cards hold bits that can be set once and never cleared. Reading a block with keys gives zeros for key A: the card does not tell it.

`pn532_read_block()` wants room for 16 bytes with any card.

### Commands of the card's own

A DESFire, a bank card, a phone or an identity card has no memory to read from. It takes commands, called APDUs, and answers each. This asks any of them for the application in which NFC Type 4 tags keep their data:

```c
static const uint8_t select[] = {
    0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00,
};
uint8_t answer[64];

if (pn532_exchange(&reader, select, sizeof(select), answer, sizeof(answer)) == PN532_ERR_NONE)
{
    uint16_t len = reader.data.answer_len;

    /* The last two bytes say how it went. 0x90 0x00 is yes. */
    if ((len >= 2) && (answer[len - 2] == 0x90) && (answer[len - 1] == 0x00))
    {
        /* It has one. */
    }
}
```

`PN532_ERR_NONE` means that the card has answered. Whether it said yes or no is in those two bytes.

A FeliCa has commands of another form: the length first, which counts itself, then the command. It answers in the same form:

```c
static const uint8_t poll[] = { 0x06, 0x00, 0xFF, 0xFF, 0x01, 0x00 };
uint8_t answer[20];

pn532_exchange(&reader, poll, sizeof(poll), answer, sizeof(answer));   /* 18 and 19: its system */
```

- 262 bytes at most, each way. An answer that is longer than there is room gives `PN532_ERR_INVALID`, and `answer_len` says how long it was
- A card may think for seconds. After 10 s the library gives up, with `PN532_ERR_TIMEOUT`
- **After any error the card has to be found again.** What the two had agreed on before, such as an open session, is lost then, and `pn532_find()` finds the card as a new one

### Without waiting

Each call has a form that starts a job and returns at once. `pn532_process()` moves the job on, and says how it goes. Call it on every pass of your main loop:

```c
while (1)
{
    pn532_err_t err = pn532_process(&reader);

    if (err == PN532_ERR_NONE)
    {
        show(reader.data.uid, reader.data.uid_len);
    }

    if (err != PN532_ERR_BUSY)
    {
        pn532_find_nb(&reader);
    }

    /* The rest of your program. */
}
```

- `PN532_ERR_BUSY` while the job runs, then `PN532_ERR_NONE` or the error that ended it, until another job starts
- What a call ending in `_nb` was given to read from or to write to has to stay until the job has ended
- Any other call on the reader during a job returns `PN532_ERR_BUSY`, and does no harm to it

It does not matter how often you call it: a late call only makes the job end later. The longest call moves some 275 bytes over the SPI, which is about 0.5 ms at 5 MHz. Only one call waits: after an error of the reader the next job begins with waking it up, which takes 3 ms.

### Several readers

One handle and one chip select pin for each, and they can share the SPI:

```c
pn532_t in, out;

pn532_init(&in, &hspi1, CS1_GPIO_Port, CS1_Pin);
pn532_init(&out, &hspi1, CS2_GPIO_Port, CS2_Pin);
```

Keep them 10 cm apart, or their fields disturb each other.

### With an RTOS

Set `OSAL_RTOS` in your `osal_config.h`:

| Value | For |
|---|---|
| `OSAL_RTOS_NONE` | Bare metal, no RTOS |
| `OSAL_RTOS_CMSIS_V1` | FreeRTOS through CMSIS-RTOS v1, `cmsis_os.h` |
| `OSAL_RTOS_CMSIS_V2` | FreeRTOS through CMSIS-RTOS v2, `cmsis_os2.h` |
| `OSAL_RTOS_THREADX` | ThreadX, `tx_api.h` |

The calls that wait then sleep a tick at a time while the card works, and your other threads run.

Start the RTOS first. With one set, call every function from a thread, `pn532_init()` included, and never from `main()` before the kernel starts. Use a reader from one thread only, and everything on one SPI from one thread as well: the HAL refuses a second transfer while one runs, which you get as `PN532_ERR_SPI`, but two threads can both have their chip selected before either starts one.

---

## 🧰 API

| Function | What it does |
|---|---|
| `pn532_err_t pn532_init(pn532_t *handle, SPI_HandleTypeDef *hspi, GPIO_TypeDef *cs_port, uint16_t cs_pin)` | Set up one reader, and check that it answers. Takes about 15 ms, and 0.1 s when none does |
| `pn532_err_t pn532_set_key(pn532_t *handle, pn532_key_t type, const uint8_t key[6])` | The key for Classic cards, `PN532_KEY_A` or `PN532_KEY_B` |
| `pn532_err_t pn532_set_password(pn532_t *handle, const uint8_t password[4])` | The password for NTAG cards, or `NULL` for none |
| `pn532_err_t pn532_find(pn532_t *handle)` | Look once for a card that was not there before |
| `pn532_err_t pn532_read(pn532_t *handle, uint16_t address, void *data, uint16_t len)` | Read from the bytes that are yours |
| `pn532_err_t pn532_write(pn532_t *handle, uint16_t address, const void *data, uint16_t len)` | Write to them |
| `pn532_err_t pn532_read_block(pn532_t *handle, uint8_t block, uint8_t data[16])` | Read one block by the card's number for it |
| `pn532_err_t pn532_write_block(pn532_t *handle, uint8_t block, const uint8_t *data)` | Write one: 16 bytes on a Classic, 4 on the others |
| `pn532_err_t pn532_exchange(pn532_t *handle, const void *command, uint16_t len, void *answer, uint16_t size)` | Send a command to a card that takes them, and get its answer |
| `pn532_find_nb()`, `pn532_read_nb()`, `pn532_write_nb()`, `pn532_read_block_nb()`, `pn532_write_block_nb()`, `pn532_exchange_nb()` | The same six as a job. They return at once |
| `pn532_err_t pn532_process(pn532_t *handle)` | Move the job on, and say how it goes |

| Error | Means |
|---|---|
| `PN532_ERR_NONE` | Done, or a job was started |
| `PN532_ERR_INVALID` | No `pn532_init()`, an SPI set up wrong, an address, a length or a block that the card does not have, a command to a card that takes none, or an answer longer than there was room |
| `PN532_ERR_BUSY` | A job runs |
| `PN532_ERR_SPI` | The HAL refused a transfer, or timed it out |
| `PN532_ERR_NO_DEVICE` | The reader does not answer: not there, wired wrong, or its switches are not at SPI |
| `PN532_ERR_NO_CARD` | No new card, or the card was taken away |
| `PN532_ERR_CARD` | The card's answer came with a bit wrong, as at the edge of the field. Try again |
| `PN532_ERR_KEY` | The card did not take the key or the password |
| `PN532_ERR_REFUSED` | The card does not let this block be read or written |
| `PN532_ERR_TIMEOUT` | The reader took a command and did not come to an end: its power or a wire, or a card that thinks for more than 10 s |

`data.sak` is the byte by which a card of type A says what it is. `info.version` and `info.revision` are the reader's firmware, 1 and 6.

None of the functions may be called from an interrupt.

A `NULL` pointer is a bug in the calling code, so it is not returned as an error: `assert_param()` stops at it, the way the HAL does. That needs **Enable Full Assert** in CubeMX (Project Manager, Code Generator), which defines `USE_FULL_ASSERT`. Turn it on while developing, and a `NULL` lands in `assert_failed()` with the file and line. Without it, nothing checks.

What is not in it: the chip's I2C and UART, its interrupt pin and its sleep, being a card or talking to another reader, Jewel cards, the value blocks of a Classic with their add and subtract, the files of a DESFire, and the NDEF format in which a phone puts a link on a tag. `pn532_read()` gives the bytes of it.

---

## 🧪 Running the tests

The tests run on your PC, not on hardware. The HAL and osal are replaced by fakes, and the reader and the cards are made up. The reader answers over the SPI as its user manual has it, with its frames, check bytes and times, and sleeps until it is woken. The cards are of every kind: they sleep after an error, keep silent to a wrong key, change their number as a phone does, and take the longest time their datasheets give. Every byte of every kind of card is read and written and compared, commands and answers of every length are sent, each bit of an answer is turned over in turn, the SPI fails at each transfer, and the card leaves at each step. You need cmake and any C compiler, nothing else: [Unity](https://github.com/ThrowTheSwitch/Unity) is vendored into `test/unity/`, so there is nothing to install.

One command does everything:

```bash
python test/run_tests.py
```

It configures, builds and runs the suite, then tells you plainly whether it passed. The RTOS is osal's, with its own tests. Add `--clean` to start from an empty build folder.

If you prefer doing it by hand:

```bash
cmake -S test -B test/build
cmake --build test/build
ctest --test-dir test/build --output-on-failure
```

---

## 🛠️ Troubleshooting

**`PN532_ERR_INVALID` from `pn532_init()`.** Look at the SPI in CubeMX: **8 Bits**, **CPOL Low** and **CPHA 1 Edge**. On many families CubeMX begins with 4 bits.

**`PN532_ERR_NO_DEVICE`.** First the two switches: they come at UART, and count only when the power comes on. Then MISO and MOSI the wrong way round, a baud rate above 5 MBits/s, or another chip select pin than the one given. The pin row of these boards comes loose, and has to be soldered.

**It answers, and finds no card.** Hold the card flat on the antenna. Then the supply: the field takes up to 150 mA, and a wire too thin or a weak 3.3 V is enough to stop it.

**`PN532_ERR_CARD` now and then.** The card is at the edge of the field, or metal is behind the antenna. Try again, or hold it closer.

**`PN532_ERR_KEY` on a card that was in use before.** Its keys were changed, as on hotel and transport cards. A tag that a phone wrote to has other keys as well.

**`PN532_ERR_KEY` on every NTAG.** A password is set, and the card has none. Call `pn532_set_password(&reader, NULL)`.

**The number is another one each time.** A phone, or a card that hides its own, as bank cards and passports may. The first byte is `0x08` then on type A.

**A phone is not found.** Its screen has to be on, and NFC too. Many answer only with an app that plays a card, such as one for payment.

**`PN532_ERR_NO_CARD` from `pn532_exchange()`.** The card has left, or it did not answer: a FeliCa keeps silent to a command it does not know.

**`PN532_ERR_SPI`.** Another transfer on the same SPI was running, from another thread or an interrupt.

## 🤝 Contributing

Bug reports and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) for the style rules and how to run the tests. Nothing to sign, just open a pull request.

---

## 💖 Support

I write these libraries in my own time and give them away, because good tools should be easy to get. If this one saved you an afternoon, there are two things that genuinely help:

**⭐ Star the repo.** It costs you one click, it helps other engineers find the library, and it is the main reason I keep going.

**☕ [Buy me a coffee on Ko-fi](https://ko-fi.com/nimaltd).** Any amount is a real motivation to keep writing, documenting and maintaining this work.

[![GitHub](https://img.shields.io/badge/GitHub-Follow-black?style=for-the-badge&logo=github)](https://github.com/NimaLTD)
[![YouTube](https://img.shields.io/badge/YouTube-Subscribe-red?style=for-the-badge&logo=youtube)](https://youtube.com/@nimaltd)
[![Instagram](https://img.shields.io/badge/Instagram-Follow-purple?style=for-the-badge&logo=instagram)](https://instagram.com/github.nimaltd)
[![LinkedIn](https://img.shields.io/badge/LinkedIn-Connect-blue?style=for-the-badge&logo=linkedin)](https://linkedin.com/in/nimaltd)
[![Email](https://img.shields.io/badge/Email-Contact-red?style=for-the-badge&logo=gmail)](mailto:nima.askari@gmail.com)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support-orange?style=for-the-badge&logo=ko-fi)](https://ko-fi.com/nimaltd)

---

## 📜 License

Apache License 2.0. See [LICENSE.md](LICENSE.md).

You are free to use this in commercial and closed source products. What the license asks in return is that you keep the copyright notice and pass along the [NOTICE](NOTICE) file, so the credit travels with the code.

The test folder vendors [Unity](https://github.com/ThrowTheSwitch/Unity) under its own MIT license, kept in [test/unity/LICENSE.txt](test/unity/LICENSE.txt). It is only used for testing and is not part of what you flash to a device.
