// 辞書をファームに埋め込む場合の入れ物。既定は空（S: から読む）。
#include "sgime_internal.h"

#ifdef SGIME_EMBED_DICT
extern const unsigned char _binary_sgnanoime_dic_start[];
extern const unsigned char _binary_sgnanoime_dic_end[];

const uint8_t *sgime_default_dictionary(size_t *size) {
    if (size)
        *size =
            (size_t)(_binary_sgnanoime_dic_end - _binary_sgnanoime_dic_start);
    return _binary_sgnanoime_dic_start;
}
#else
const uint8_t *sgime_default_dictionary(size_t *size) {
    if (size)
        *size = 0;
    return NULL;
}
#endif
