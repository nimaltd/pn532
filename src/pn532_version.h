/**
 * @file        pn532_version.h
 * @brief       The version of pn532, written by libNIMA from libnima.yml.
 *
 * Change version: in libnima.yml, not this file. libNIMA writes it again on every
 * install, and its editor whenever it saves libnima.yml.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef PN532_VERSION_H
#define PN532_VERSION_H

#define PN532_VERSION_MAJOR      1
#define PN532_VERSION_MINOR      0
#define PN532_VERSION_PATCH      0

/** The version as one number, for #if PN532_VERSION >= PN532_VERSION_OF(1, 2, 0). */
#define PN532_VERSION_OF(major, minor, patch)  ((major) * 65536UL + (minor) * 256UL + (patch))
#define PN532_VERSION            PN532_VERSION_OF(PN532_VERSION_MAJOR, PN532_VERSION_MINOR, PN532_VERSION_PATCH)

/** The version as text, such as "1.2.0", made from the three numbers. */
#define PN532_VERSION_STRING     PN532_VERSION_TEXT(PN532_VERSION_MAJOR) "." \
                                 PN532_VERSION_TEXT(PN532_VERSION_MINOR) "." \
                                 PN532_VERSION_TEXT(PN532_VERSION_PATCH)
#define PN532_VERSION_TEXT(x)    PN532_VERSION_TEXT_(x)
#define PN532_VERSION_TEXT_(x)   #x

#endif /* PN532_VERSION_H */
