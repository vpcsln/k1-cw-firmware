#ifndef TRAINER_CW_CORPORA_H
#define TRAINER_CW_CORPORA_H

#include <stdbool.h>
#include <stdint.h>

#define CW_COURSE_M32     0u
#define CW_COURSE_LCWO    1u
#define CW_COURSE_CWA     2u
#define CW_COURSE_LICW    3u
#define CW_COURSE_CUSTOM  4u
#define CW_COURSE_COUNT   5u

#define CONT_EU  0x01u
#define CONT_NA  0x02u
#define CONT_SA  0x04u
#define CONT_AF  0x08u
#define CONT_AS  0x10u
#define CONT_OC  0x20u
#define CONT_ALL 0x3Fu

#define CW_ABBR_COUNT     242u
#define CW_WORD_COUNT     451u
#define CW_PREFIX_COUNT   180u
#define CW_QSO_NAME_COUNT 36u
#define CW_QSO_QTH_COUNT  39u
#define CW_QSO_RIG_COUNT  16u
#define CW_QSO_ANT_COUNT  12u
#define CW_QSO_WX_COUNT   12u
#define CW_QSO_SOTA_COUNT 15u
#define CW_QSO_POTA_COUNT 12u

typedef struct {
    char    pfx[4];
    uint8_t cont;
    uint8_t zone;
    uint8_t weight;
} cw_prefix_t;

typedef struct {
    char    text[11];
    uint8_t cont;
} cw_qso_item_t;

/* Built-in Koch course loader (applies LICW carousel rotation when course == CW_COURSE_LICW).
 * Writes symbol tokens (from MORSE_FromCourseChar) into out[0..len-1], returns count (<= 51).
 * Also outputs lesson_min, lesson_max, and 64-bit stop mask (bit k = lesson k+1 is a valid stop). */
uint8_t CW_CorporaLoadCourse(uint8_t course, uint8_t licw_carousel,
                             const uint8_t *custom_syms, uint8_t custom_len,
                             uint8_t *out_syms, uint8_t *lesson_min,
                             uint8_t *lesson_max, uint64_t *stop_mask);

/* Next valid lesson stop >= target (and <= max_l), or stop before cur. */
uint8_t CW_CorporaNextStop(uint8_t target, uint8_t max_l, uint64_t stop_mask);
uint8_t CW_CorporaPrevStop(uint8_t cur, uint8_t min_l, uint64_t stop_mask);

/* Read single word or abbreviation by index (0..count-1). Returns length. */
uint8_t CW_CorporaGetWord(uint16_t idx, char *dst, uint8_t cap);
uint8_t CW_CorporaGetAbbrev(uint16_t idx, char *dst, uint8_t cap);

/* Pick random English word or CW abbreviation matching allowed_mask (51-bit symbol mask)
 * and length limits [min_len, max_len]. Returns length (0 if none match). */
uint8_t CW_CorporaPickWord(uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                           uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickAbbrev(uint64_t allowed_mask, uint8_t min_len, uint8_t max_len,
                             uint32_t *rng, char *dst, uint8_t cap);

/* Generate realistic international callsign or prefix (Morserino-32 weighted prefix algorithm).
 * region: 0=All, 1=EU, 2=NA, 3=SA, 4=AF, 5=AS, 6=OC, 7=VK/ZL.
 * max_len: 0=Unlimited, else 3..6.
 * Outputs continent mask and CQ zone if non-NULL. Returns length. */
uint8_t CW_CorporaGenCall(uint8_t region, uint8_t max_len, bool prefix_only,
                          uint32_t *rng, char *dst, uint8_t cap,
                          uint8_t *out_cont, uint8_t *out_zone);

/* QSO Bot content pickers (continent-matched). */
uint8_t CW_CorporaPickName(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickQth(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickRig(uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickAnt(uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickWx(uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickSota(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);
uint8_t CW_CorporaPickPota(uint8_t cont, uint32_t *rng, char *dst, uint8_t cap);

/* Default built-in practice text for File Player first boot. */
uint16_t CW_CorporaGetDefaultFileText(char *dst, uint16_t cap);

/* Fast xorshift32 PRNG */
uint32_t CW_RngNext(uint32_t *state);

#endif
