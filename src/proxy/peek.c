/* --show 로 중계 중인 데이터를 텍스트나 16진수로 출력 (담당: B) */
#include "peek.h"

#include <stdio.h>

#include "record.h"

#define PEEK_HEX_MAX 256
#define PEEK_TEXT_MAX 256
#define HEX_PER_LINE 16

static const char *dir_name(int dir)
{
    return dir == REC_DIR_C2S ? "C→S" : "S→C";
}

/* UTF-8 첫 바이트를 보고 몇 바이트짜리 글자인지 돌려준다. 첫 바이트로 쓸 수 없으면 0 */
static size_t utf8_seq_len(unsigned char b)
{
    if (b >= 0xC2 && b <= 0xDF) {
        return 2;
    }
    if (b >= 0xE0 && b <= 0xEF) {
        return 3;
    }
    if (b >= 0xF0 && b <= 0xF4) {
        return 4;
    }
    return 0;
}

static int is_text(const unsigned char *data, size_t len)
{
    size_t i = 0;

    while (i < len) {
        unsigned char b = data[i];
        if (b < 0x80) {
            if ((b < 0x20 || b == 0x7F) && b != '\n' && b != '\r' && b != '\t') {
                return 0;
            }
            i++;
            continue;
        }
        size_t n = utf8_seq_len(b);
        if (n == 0 || i + n > len) {
            return 0;
        }
        for (size_t k = 1; k < n; k++) {
            if ((data[i + k] & 0xC0) != 0x80) {
                return 0;
            }
        }
        i += n;
    }
    return 1;
}

/* 텍스트를 max 바이트 안에서 자를 위치. UTF-8 글자 중간에서 자르면 깨진 글자가 찍히므로
 * 이어지는 바이트(10xxxxxx)가 아닌 곳까지 물러선다 */
static size_t text_cut(const unsigned char *data, size_t len, size_t max)
{
    size_t cut = len < max ? len : max;

    while (cut > 0 && cut < len && (data[cut] & 0xC0) == 0x80) {
        cut--;
    }
    return cut;
}

static void print_text(const unsigned char *data, size_t len)
{
    size_t shown = text_cut(data, len, PEEK_TEXT_MAX);

    for (size_t i = 0; i < shown; i++) {
        switch (data[i]) {
        case '\n':
            fputs("\\n", stdout);
            break;
        case '\r':
            fputs("\\r", stdout);
            break;
        case '\t':
            fputs("\\t", stdout);
            break;
        default:
            putchar(data[i]);
            break;
        }
    }
    if (shown < len) {
        printf("… (총 %zu바이트)", len);
    }
    putchar('\n');
}

static void print_hex_line(const unsigned char *data, size_t off, size_t n)
{
    printf("%04zx  ", off);
    for (size_t k = 0; k < HEX_PER_LINE; k++) {
        if (k < n) {
            printf("%02x ", data[off + k]);
        } else {
            fputs("   ", stdout);
        }
    }
    putchar(' ');
    for (size_t k = 0; k < n; k++) {
        unsigned char b = data[off + k];
        putchar(b >= 0x20 && b < 0x7F ? b : '.');
    }
    putchar('\n');
}

static void print_hex(const unsigned char *data, size_t len)
{
    size_t shown = len < PEEK_HEX_MAX ? len : PEEK_HEX_MAX;

    for (size_t off = 0; off < shown; off += HEX_PER_LINE) {
        size_t n = shown - off < HEX_PER_LINE ? shown - off : HEX_PER_LINE;
        print_hex_line(data, off, n);
    }
    if (len > shown) {
        printf("… (총 %zu바이트)\n", len);
    }
}

void peek_print(unsigned conn_id, int dir, const unsigned char *data, size_t len)
{
    if (is_text(data, len)) {
        printf("[#%u %s %zuB] ", conn_id, dir_name(dir), len);
        print_text(data, len);
    } else {
        printf("[#%u %s %zuB]\n", conn_id, dir_name(dir), len);
        print_hex(data, len);
    }
    fflush(stdout);
}
