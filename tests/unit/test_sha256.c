#include <stdio.h>
#include <string.h>
#include "sha256.h"

static int check_digest(const char *name,
                        const void *input,
                        size_t length,
                        const char *expected)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[INFINOS_SHA256_DIGEST_SIZE];
    char actual[INFINOS_SHA256_DIGEST_SIZE * 2U + 1U];

    infinos_sha256(input, length, digest);

    for (unsigned i = 0; i < INFINOS_SHA256_DIGEST_SIZE; ++i) {
        actual[i * 2U] = hex[digest[i] >> 4];
        actual[i * 2U + 1U] = hex[digest[i] & 0x0fU];
    }
    actual[sizeof(actual) - 1U] = '\0';

    if (strcmp(actual, expected) != 0) {
        printf("FAIL: %s\nExpected: %s\nActual:   %s\n",
               name, expected, actual);
        return 0;
    }

    printf("PASS: %s\n", name);
    return 1;
}

int main(void)
{
    int passed = 1;

    passed &= check_digest(
        "SHA-256 empty input",
        "",
        0,
        "e3b0c44298fc1c149afbf4c8996fb924"
        "27ae41e4649b934ca495991b7852b855"
    );

    passed &= check_digest(
        "SHA-256 abc",
        "abc",
        3,
        "ba7816bf8f01cfea414140de5dae2223"
        "b00361a396177a9cb410ff61f20015ad"
    );

    passed &= check_digest(
        "SHA-256 56-byte padding boundary",
        "abcdbcdecdefdefgefghfghighijhijk"
        "ijkljklmklmnlmnomnopnopq",
        56,
        "248d6a61d20638b8e5c026930c3e6039"
        "a33ce45964ff2167f6ecedd419db06c1"
    );

    passed &= check_digest(
        "SHA-256 multi-block input",
        "abcdefghbcdefghicdefghijdefghijk"
        "efghijklfghijklmghijklmnhijklmno"
        "ijklmnopjklmnopqklmnopqrlmnopqrs"
        "mnopqrstnopqrstu",
        112,
        "cf5b16a778af8380036ce59e7b049237"
        "0b249b11e8f07a51afac45037afee9d1"
    );

    return passed ? 0 : 1;
}
