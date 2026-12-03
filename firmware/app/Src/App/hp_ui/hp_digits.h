/**
 * hp_digits.h - 主界面大号数字字模。
 *
 * 由 tools/gen_digits.py 生成,勿手改。
 */
#ifndef HP_DIGITS_H
#define HP_DIGITS_H

#include <stdint.h>

/** 数字位图尺寸。 */
#define HP_DIGIT_W 20
#define HP_DIGIT_H 32

/** 每位数字占用的水平步进(位图宽 + 间距)。 */
#define HP_DIGIT_ADVANCE 22

/** 字模索引表,下标 0..9 对应字符 '0'..'9'。 */
extern const uint8_t *const hp_digits[10];

#endif /* HP_DIGITS_H */
