#ifndef CW_MORSE_TABLES_H
#define CW_MORSE_TABLES_H

#include <stdbool.h>
#include <stdint.h>

/* 51-symbol ITU + amateur prosigns table (matches Morserino-32 & Alt2 v9.00).
 * Indices:
 *   0..25  : 'A'..'Z'
 *   26..35 : '0'..'9'
 *   36..44 : '.', ',', ':', '-', '/', '=', '?', '@', '+'
 *   45..50 : Prosigns MORSE_AS..MORSE_BK
 */
#define MORSE_SYMBOLS       51u
#define MORSE_ELEMENTS_MAX  7u

/* Single-byte symbol tokens for prosigns & special player controls */
#define MORSE_AS            0x01u   /* <AS> .-...   */
#define MORSE_KA            0x02u   /* <KA> -.-.-   */
#define MORSE_KN            0x03u   /* <KN> -.--.   */
#define MORSE_SK            0x04u   /* <SK> ...-.-  */
#define MORSE_VE            0x05u   /* <VE> ...-.   */
#define MORSE_BK            0x06u   /* <BK> -...-.- */
#define MORSE_PROSIGN_LAST  0x06u

#define MORSE_PAUSE         0x07u   /* <P>  3x word space pause */
#define MORSE_TONE_TOGGLE   0x08u   /* <T>  alternate pitch shift */
#define MORSE_ERASE         0xFEu   /* <ERR> >= 7 consecutive dits */

/* Encode symbol ('A'..'Z','a'..'z','0'..'9',punct,MORSE_AS..MORSE_BK) ->
 * 1-byte MSB-sentinel code (bit len = 1, bits len-1..0 = 0 dit / 1 dah),
 * or 0 if not representable (space or unknown). */
uint8_t MORSE_Encode(uint8_t sym);

/* Decode 1-byte MSB-sentinel code (2..255) -> symbol, or 0 if invalid. */
uint8_t MORSE_Decode(uint8_t code);

/* Map symbol -> index 0..50, or -1 if not in the 51-symbol table. */
int8_t  MORSE_Index(uint8_t sym);

/* Map index 0..50 -> symbol (0 if out of range). */
uint8_t MORSE_SymAt(uint8_t idx);

/* Number of elements (1..7) in a Morse code byte (0 if code < 2). */
uint8_t MORSE_CodeLen(uint8_t code);

/* Format display label: "A", "+", "<SK>", "<BK>", etc. Returns length. */
uint8_t MORSE_Label(uint8_t sym, char *dst, uint8_t cap);

/* Short 1-char printable representation for fixed-width panes ('*' for prosign, '?' invalid). */
char    MORSE_ShortChar(uint8_t sym);

/* Format element pattern string (".-", "-...", etc.). Returns length. */
uint8_t MORSE_Pattern(uint8_t sym, char *dst, uint8_t cap);

/* Parse human-readable text (with <AR>,<BT>,<AS>,<KA>,<KN>,<SK>,<VE>,<BK>,<P>,<T>,
 * and optional {CALL} expansion using my_call) into symbol tokens. Returns count. */
uint8_t MORSE_ParseText(const char *text, const char *my_call, uint8_t *out, uint8_t max_out);

/* Parse compact Morserino/Alt2 course-char token (uppercase K,S,N,A,E,B = prosigns,
 * lowercase a-z -> 'A'-'Z'). */
uint8_t MORSE_FromCourseChar(char c);

#endif
