// 音源の試験用メロディ（音程・波形切替・エンベロープの確認用）
#ifndef SGNANO_AUDIO_AUDIOTEST_H
#define SGNANO_AUDIO_AUDIOTEST_H

// audio_init() の後に呼ぶ
void audiotest_start(void);

// 約10msごとに呼ぶ。ノートの切替とエンベロープ（波形テーブルの音量書き換え）を行う。
// キー入力の読み取りは行わない（呼び出し側が読み、audiotest_key() へ渡す）
void audiotest_tick(void);

// USB-CDC から読んだ1文字を渡す。音源側で扱わないキーは無視する
void audiotest_key(int c);

// いま何を鳴らしているかを短く書く（画面のステータス行用。例 "melody" "solo v3" "manual sine"）
void audiotest_describe(char *buf, unsigned n);

#endif
