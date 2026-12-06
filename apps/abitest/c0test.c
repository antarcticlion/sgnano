// ABI 5.19 の試し（2026-11-24）: Core 1 から Core 0 サブタスクを起動・並列計算・同期・描画影響検証。
// 引数なし: 自動テスト（C0TEST RESULT: PASS/FAIL n/m）
// 引数 "loop": シェルの bg / ps / suspend / resume / ends 試験用に Core 0 サブタスクを回し続ける
#include "sgx_api.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

static unsigned n_ok, n_all;
static void say(const char *s) {
    sgx->term_write(s, (unsigned)strlen(s));
    sgx->log(s, (unsigned)strlen(s));
}
static void check(int c, const char *w) {
    char b[160];
    n_all++;
    if (c)
        n_ok++;
    snprintf(b, sizeof b, "%s %s\n", (c ? "  ok  " : "  NG  "), w);
    say(b);
}

// ---- テスト 1: 単一サブタスク + core_id + float/double + sem_give ----
typedef struct {
    volatile uint32_t seen_core;
    volatile int seen_prog_id;
    volatile uint32_t isum;
    volatile float fsum;
    volatile double dsum;
    sgx_sem_t *done_sem;
} basic_arg_t;

static void basic_worker(void *p) {
    basic_arg_t *a = (basic_arg_t *)p;
    a->seen_core = sgx->core_id();
    a->seen_prog_id = sgx->program_id();
    uint32_t is = 0;
    float fs = 0.0f;
    double ds = 0.0;
    for (uint32_t i = 1; (i <= 5000u); (i++)) {
        is += ((i * 3u));
        fs += ((1.0f / (float)i));
        ds += ((1.0 / ((double)i * (double)i)));
    }
    a->isum = is;
    a->fsum = fs;
    a->dsum = ds;
    if (a->done_sem)
        sgx->sem_give(a->done_sem);
}

// ---- テスト 2: 複数サブタスク同時ラウンドロビン + DCP 独立性 + sleep_us/yield ----
typedef struct {
    unsigned id;
    volatile uint32_t seen_core;
    volatile double result;
    volatile uint32_t ticks;
} multi_arg_t;

static void multi_worker(void *p) {
    multi_arg_t *a = (multi_arg_t *)p;
    a->seen_core = sgx->core_id();
    const double base = ((1.0 + ((double)(a->id + 1u) * 0.25)));
    double acc = 0.0;
    for (unsigned k = 0; (k < 200u); (k++)) {
        for (unsigned j = 1; (j <= 100u); (j++)) {
            acc += sqrt((base + ((double)j * 0.01)));
        }
        a->ticks = ((k + 1u));
        if (((k & 31u) == 0u))
            sgx->sleep_us(200);
        else if (((k & 15u) == 0u))
            sgx->yield();
    }
    a->result = acc;
}

// ---- テスト 3: 2 コア並列計算ベンチマーク（マンデルブロ集合 double(DCP): Core 1 単独 vs Core 1 + Core 0）----
static uint32_t __attribute__((noinline))
mandel_rows(unsigned y0, unsigned y1, unsigned w, unsigned h, unsigned max_it) {
    uint32_t total = 0;
    for (unsigned py = y0; (py < y1); (py++)) {
        const double ci = ((-1.2 + ((2.4 * (double)py) / (double)h)));
        for (unsigned px = 0; (px < w); (px++)) {
            const double cr = ((-2.0 + ((3.0 * (double)px) / (double)w)));
            double zr = 0.0, zi = 0.0;
            unsigned it = 0;
            while (((it < max_it) && (((zr * zr) + (zi * zi)) <= 4.0))) {
                const double nt = ((((zr * zr) - (zi * zi)) + cr));
                zi = ((((2.0 * zr) * zi) + ci));
                zr = nt;
                it++;
            }
            total += it;
        }
    }
    return total;
}

typedef struct {
    unsigned y0, y1, w, h, max_it;
    volatile uint32_t out;
    volatile uint32_t elapsed_us;
    sgx_sem_t *done_sem;
} bench_arg_t;

static void bench_worker(void *p) {
    bench_arg_t *a = (bench_arg_t *)p;
    const uint64_t t0 = sgx->us();
    a->out = mandel_rows(a->y0, a->y1, a->w, a->h, a->max_it);
    a->elapsed_us = (uint32_t)(sgx->us() - t0);
    if (a->done_sem)
        sgx->sem_give(a->done_sem);
}

// SRAM 上にコピーして実行する位置独立整数ベンチマーク（XIP 競合のない純粋 2 コア並列性能測定用）
static uint32_t __attribute__((noinline)) pic_compute(uint32_t seed,
                                                      uint32_t iters) {
    uint32_t x = ((seed ^ 0x9E3779B9u));
    uint32_t acc = 0;
    for (uint32_t i = 0; (i < iters); (i++)) {
        x ^= ((x << 13));
        x ^= ((x >> 17));
        x ^= ((x << 5));
        acc += (((x & 0xFFFFu) ^ (x >> 16)));
    }
    return acc;
}
static void __attribute__((noinline)) pic_compute_end(void) {
}

typedef uint32_t (*pic_fn_t)(uint32_t, uint32_t);
typedef struct {
    pic_fn_t fn;
    uint32_t seed, iters;
    volatile uint32_t out;
    volatile uint32_t elapsed_us;
    sgx_sem_t *done_sem;
} sram_bench_arg_t;

static void sram_bench_worker(void *p) {
    sram_bench_arg_t *a = (sram_bench_arg_t *)p;
    const uint64_t t0 = sgx->us();
    a->out = a->fn(a->seed, a->iters);
    a->elapsed_us = (uint32_t)(sgx->us() - t0);
    if (a->done_sem)
        sgx->sem_give(a->done_sem);
}

// ---- テスト 6: Core 0 サブタスクのスタックオーバーフロー隔離試験用 ----
static volatile uint32_t stkof_sink;
static uint32_t __attribute__((noinline)) blow_stack(uint32_t depth) {
    volatile uint32_t pad[64];
    pad[0] = depth;
    pad[63] = ((depth ^ 0x55AAu));
    stkof_sink += ((pad[0] + pad[63]));
    if ((depth == 0u))
        return stkof_sink;
    return ((blow_stack((depth - 1u)) + pad[(depth & 63u)]));
}
static void stkof_worker(void *p) {
    (void)p;
    (void)blow_stack(200u);
}

// ---- テスト 4: ps / task_info 確認用 + loop モード用ワーカー ----
static volatile uint32_t loop_counter;
static volatile bool loop_stop;

static void spin_worker(void *p) {
    (void)p;
    while (((!loop_stop) && (!sgx->stop_requested()))) {
        uint32_t v = loop_counter;
        for (unsigned i = 0; (i < 4000u); (i++))
            v = (((v * 1664525u) + 1013904223u));
        loop_counter = v;
    }
}

// ---- テスト 5: task_exit 確認用 ----
static volatile uint32_t early_step;
static void early_exit_worker(void *p) {
    (void)p;
    early_step = 1u;
    sgx->task_exit();
    early_step = 2u; // 到達してはいけない
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    char b[192];

    // Core 0 STKOF 隔離試験モード（VGA・本体を落とさずに親プログラムだけ code 139 で終了する）
    if (((argc >= 2) && (strcmp(argv[1], "stkof") == 0))) {
        if ((!api->task_create_core0)) {
            say("no task_create_core0\n");
            return 1;
        }
        say("c0test stkof: spawning Core 0 worker with 1KB stack to trigger STKOF...\n");
        sgx_task_t *t =
            api->task_create_core0(stkof_worker, NULL, 1024, true, "c0stkof");
        if ((!t)) {
            say("task_create_core0 failed\n");
            return 1;
        }
        (void)api->task_join(t, 2000000u);
        while ((!api->stop_requested()))
            api->sleep_us(20000);
        return 0;
    }

    // シェル試験用 loop モード（bg / ps / suspend / resume / ends）
    if (((argc >= 2) && (strcmp(argv[1], "loop") == 0))) {
        if ((!api->task_create_core0)) {
            say("no task_create_core0\n");
            return 1;
        }
        loop_stop = false;
        loop_counter = 1u;
        sgx_task_t *t =
            api->task_create_core0(spin_worker, NULL, 4096, true, "c0spin");
        if ((!t)) {
            say("task_create_core0 failed\n");
            return 1;
        }
        snprintf(b, sizeof b, "c0test loop started (main=C%u, worker=c0spin)\n",
                 api->core_id());
        say(b);
        while ((!api->stop_requested())) {
            api->sleep_us(100000);
        }
        loop_stop = true;
        (void)api->task_join(t, 500000);
        say("c0test loop stopped cleanly\n");
        return 0;
    }

    snprintf(b, sizeof b, "c0test (ABI %u.%u, main_core=%u, prog_id=%d)\n",
             api->abi_major, api->abi_minor,
             (api->core_id ? api->core_id() : 99u), api->program_id());
    say(b);

    check(((api->abi_major > 5) ||
           ((api->abi_major == 5) && (api->abi_minor >= 19))),
          "ABI >= 5.19");
    check(((api->task_create_core0 != NULL) && (api->core_id != NULL)),
          "task_create_core0 / core_id present");
    if (((!api->task_create_core0) || (!api->core_id))) {
        snprintf(b, sizeof b, "C0TEST RESULT: FAIL %u/%u\n", n_ok, n_all);
        say(b);
        return 1;
    }
    check((api->core_id() == 1u), "main task runs on Core 1");

    // モード 1（FB なし）で計測・検証開始
    const int orig_mode = api->mode();
    (void)api->set_mode(SGX_MODE_TEXT);
    api->wait_frames(2);

    sgx_video_info_t vi0, vi1;
    api->video_info((&vi0));

    // 1. 単一サブタスク + sem_give + float/double(DCP)
    {
        basic_arg_t ba;
        memset((&ba), 0, sizeof ba);
        ba.seen_core = 99u;
        ba.done_sem = api->sem_new(0, 1);
        check((ba.done_sem != NULL), "sem_new ok");
        sgx_task_t *t =
            api->task_create_core0(basic_worker, (&ba), 4096, true, "c0basic");
        check((t != NULL), "task_create_core0 (c0basic)");
        if (t) {
            const int sr =
                ((ba.done_sem ? api->sem_take(ba.done_sem, 2000000u) : 0));
            const int jr = api->task_join(t, 2000000u);
            check((sr == 0), "Core 0 -> Core 1 sem_give woke sem_take");
            check(((jr == 0) && (!api->task_alive(t))),
                  "task_join(c0basic) ok");
            check((ba.seen_core == 0u), "worker ran on Core 0 (core_id()==0)");
            check((ba.seen_prog_id == api->program_id()),
                  "worker program_id() matches parent");

            uint32_t exp_i = 0;
            float exp_f = 0.0f;
            double exp_d = 0.0;
            for (uint32_t i = 1; (i <= 5000u); (i++)) {
                exp_i += ((i * 3u));
                exp_f += ((1.0f / (float)i));
                exp_d += ((1.0 / ((double)i * (double)i)));
            }
            const double df = fabs((double)(ba.fsum - exp_f));
            const double dd = fabs((ba.dsum - exp_d));
            snprintf(b, sizeof b, "  basic: isum=%lu fdiff=%.2e ddiff=%.2e\n",
                     (unsigned long)ba.isum, df, dd);
            say(b);
            check((((ba.isum == exp_i) && (df < 1e-4)) && (dd < 1e-12)),
                  "int/float/double(DCP) exact match on Core 0");
        }
        if (ba.done_sem)
            api->sem_free(ba.done_sem);
    }

    // 2. task_exit 確認
    {
        early_step = 0u;
        sgx_task_t *t = api->task_create_core0(early_exit_worker, NULL, 2048,
                                               true, "c0exit");
        check((t != NULL), "task_create_core0 (c0exit)");
        if (t) {
            check(((api->task_join(t, 1000000u) == 0) && (early_step == 1u)),
                  "task_exit() terminates Core 0 subtask cleanly");
        }
    }

    // 3. 3 本同時 Core 0 サブタスク + DCP 独立性 + task_info(core==0)
    {
        multi_arg_t ma[3];
        sgx_task_t *mt[3] = {NULL, NULL, NULL};
        const char *names[3] = {"c0w0", "c0w1", "c0w2"};
        for (unsigned i = 0; (i < 3u); (i++)) {
            memset((&ma[i]), 0, sizeof ma[i]);
            ma[i].id = i;
            ma[i].seen_core = 99u;
            mt[i] = api->task_create_core0(multi_worker, (&ma[i]), 4096,
                                           ((i & 1u) == 0u), names[i]);
        }
        check(((mt[0] && mt[1]) && mt[2]),
              "3 concurrent Core 0 subtasks created (SRAM + PSRAM stacks)");
        api->sleep_us(20000);

        // task_info に core==0 で見えるか確認
        sgx_task_info_t ti[32];
        const unsigned tn = api->task_info(ti, 32);
        unsigned found_c0 = 0;
        for (unsigned i = 0; ((i < tn) && (i < 32u)); (i++)) {
            if ((ti[i].core == 0u))
                found_c0++;
        }
        snprintf(b, sizeof b, "  task_info: total=%u, core0_tasks=%u\n", tn,
                 found_c0);
        say(b);
        check((found_c0 >= 1u),
              "task_info reports Core 0 subtasks with core==0");

        bool all_joined = true;
        bool all_match = true;
        for (unsigned i = 0; (i < 3u); (i++)) {
            if ((mt[i] && (api->task_join(mt[i], 5000000u) != 0)))
                all_joined = false;
            const double base = ((1.0 + ((double)(i + 1u) * 0.25)));
            double exp = 0.0;
            for (unsigned k = 0; (k < 200u); (k++))
                for (unsigned j = 1; (j <= 100u); (j++))
                    exp += sqrt((base + ((double)j * 0.01)));
            if ((((ma[i].seen_core != 0u) || (ma[i].ticks != 200u)) ||
                 (fabs((ma[i].result - exp)) > 1e-9)))
                all_match = false;
        }
        check(
            (all_joined && all_match),
            "3 concurrent Core 0 subtasks (RR + sleep/yield + DCP) exact match");
    }

    // 4. 2 コア並列計算ベンチマーク（Mode 1: FB なし）
    // 4a: PSRAM 実行 (Mandelbrot DCP) で Core 1 単独 / Core 0 単独 / 2 コア同時（64:36 配分）を詳細計測
    {
        const volatile unsigned W = 128u, H = 96u, IT = 80u;
        const volatile unsigned SPLIT =
            61u; // Core 1 ≈ 64% (0..61), Core 0 ≈ 36% (61..96)
        const uint64_t t0 = api->us();
        __asm volatile("" ::: "memory");
        const uint32_t s0 = mandel_rows(0u, SPLIT, W, H, IT);
        __asm volatile("" ::: "memory");
        // cppcheck-suppress duplicateExpression ; 計時: api->us() は呼ぶたびに進む（cppcheck は同じ値とみなす。2026-11-28）
        const uint64_t t_c1_part = ((api->us() - t0));
        const uint32_t s1 = mandel_rows(SPLIT, H, W, H, IT);
        __asm volatile("" ::: "memory");
        // cppcheck-suppress duplicateExpression ; 計時: api->us() は呼ぶたびに進む（cppcheck は同じ値とみなす。2026-11-28）
        const uint64_t t_single = ((api->us() - t0));

        bench_arg_t ba0 = {SPLIT, H, W, H, IT, 0u, 0u, api->sem_new(0, 1)};
        sgx_task_t *ta =
            api->task_create_core0(bench_worker, (&ba0), 4096, true, "c0alone");
        if (ba0.done_sem)
            (void)api->sem_take(ba0.done_sem, 5000000u);
        if (ta)
            (void)api->task_join(ta, 5000000u);
        if (ba0.done_sem)
            api->sem_free(ba0.done_sem);

        bench_arg_t ba = {SPLIT, H, W, H, IT, 0u, 0u, api->sem_new(0, 1)};
        const uint64_t t2 = api->us();
        __asm volatile("" ::: "memory");
        sgx_task_t *t =
            api->task_create_core0(bench_worker, (&ba), 4096, true, "c0bench");
        const uint32_t d0 = mandel_rows(0u, SPLIT, W, H, IT);
        __asm volatile("" ::: "memory");
        // cppcheck-suppress duplicateExpression ; 計時: api->us() は呼ぶたびに進む（cppcheck は同じ値とみなす。2026-11-28）
        const uint32_t t_dual_c1 = (uint32_t)(api->us() - t2);
        if (ba.done_sem)
            (void)api->sem_take(ba.done_sem, 5000000u);
        if (t)
            (void)api->task_join(t, 5000000u);
        const uint64_t t_dual = ((api->us() - t2));
        if (ba.done_sem)
            api->sem_free(ba.done_sem);

        const double speedup =
            ((t_dual ? ((double)t_single / (double)t_dual) : 0.0));
        snprintf(
            b, sizeof b,
            "  bench PSRAM(DCP): 1core=%lu(C1p=%lu, C0alone=%lu) dual=%lu(C1=%lu, C0=%lu) -> %.2fx\n",
            (unsigned long)t_single, (unsigned long)t_c1_part,
            (unsigned long)ba0.elapsed_us, (unsigned long)t_dual,
            (unsigned long)t_dual_c1, (unsigned long)ba.elapsed_us, speedup);
        say(b);
        check((((d0 == s0) && (ba.out == s1)) && (ba0.out == s1)),
              "dual-core PSRAM(DCP) output matches single-core");
    }
    // 4b: SRAM コピー実行（各コア別バッファで SRAM バンク競合も排除）での 2 コア並列スピードアップ測定（64:36 配分）
    {
        const uintptr_t p0 = (((uintptr_t)pic_compute & (~(uintptr_t)1u)));
        const uintptr_t p1 = (((uintptr_t)pic_compute_end & (~(uintptr_t)1u)));
        const uint32_t fsz =
            ((((p1 > p0) && ((p1 - p0) <= 512u)) ? (uint32_t)(p1 - p0) : 128u));
        void *m1 = api->sram_alloc((fsz + 16u), 8);
        void *m0 = api->sram_alloc((fsz + 16u), 8);
        // cppcheck-suppress knownConditionTrueFalse ; m1 と m0 は別々の確保（cppcheck は同じ値とみなす。2026-11-28）
        check(((m1 != NULL) && (m0 != NULL)),
              "sram_alloc for SRAM-resident kernels");
        // cppcheck-suppress knownConditionTrueFalse ; m1 と m0 は別々の確保（cppcheck は同じ値とみなす。2026-11-28）
        if ((m1 && m0)) {
            memcpy(m1, (const void *)p0, fsz);
            memcpy(m0, (const void *)p0, fsz);
            __asm volatile("dsb; isb" ::: "memory");
            pic_fn_t sfn1 = (pic_fn_t)((uintptr_t)m1 | 1u);
            pic_fn_t sfn0 = (pic_fn_t)((uintptr_t)m0 | 1u);
            const uint32_t it_c1 = 3200000u; // 64%
            const uint32_t it_c0 = 1800000u; // 36%

            const uint64_t t0 = api->us();
            const uint32_t s0 = sfn1(0x11111111u, it_c1);
            // cppcheck-suppress duplicateExpression ; 計時: api->us() は呼ぶたびに進む（cppcheck は同じ値とみなす。2026-11-28）
            const uint64_t t_c1_part = ((api->us() - t0));
            const uint32_t s1 = sfn1(0x22222222u, it_c0);
            // cppcheck-suppress duplicateExpression ; 計時: api->us() は呼ぶたびに進む（cppcheck は同じ値とみなす。2026-11-28）
            const uint64_t t_single = ((api->us() - t0));

            sram_bench_arg_t sa = {sfn0, 0x22222222u, it_c0,
                                   0u,   0u,          api->sem_new(0, 1)};
            const uint64_t t2 = api->us();
            sgx_task_t *t = api->task_create_core0(sram_bench_worker, (&sa),
                                                   4096, true, "c0sram");
            const uint32_t d0 = sfn1(0x11111111u, it_c1);
            // cppcheck-suppress duplicateExpression ; 計時: api->us() は呼ぶたびに進む（cppcheck は同じ値とみなす。2026-11-28）
            const uint32_t t_dual_c1 = (uint32_t)(api->us() - t2);
            if (sa.done_sem)
                (void)api->sem_take(sa.done_sem, 5000000u);
            if (t)
                (void)api->task_join(t, 5000000u);
            const uint64_t t_dual = ((api->us() - t2));
            if (sa.done_sem)
                api->sem_free(sa.done_sem);

            const double speedup =
                ((t_dual ? ((double)t_single / (double)t_dual) : 0.0));
            snprintf(
                b, sizeof b,
                "  bench SRAM(64:36): 1core=%lu(C1p=%lu) dual=%lu(C1=%lu, C0=%lu) -> %.2fx\n",
                (unsigned long)t_single, (unsigned long)t_c1_part,
                (unsigned long)t_dual, (unsigned long)t_dual_c1,
                (unsigned long)sa.elapsed_us, speedup);
            say(b);
            check(((d0 == s0) && (sa.out == s1)),
                  "dual-core SRAM output matches single-core");
            check((speedup >= 1.40),
                  "dual-core (C1+C0) SRAM speedup >= 1.40x in Mode 1");
        }
        if (m0)
            api->sram_free(m0);
        if (m1)
            api->sram_free(m1);
    }

    api->video_info((&vi1));
    const uint32_t du1 = ((vi1.underrun - vi0.underrun));
    const uint32_t ds1 = ((vi1.fifo_stall - vi0.fifo_stall));
    const uint32_t dr1 = ((vi1.recover - vi0.recover));
    snprintf(b, sizeof b,
             "  Mode 1 video delta: underrun=%lu fifo_stall=%lu recover=%lu\n",
             (unsigned long)du1, (unsigned long)ds1, (unsigned long)dr1);
    say(b);
    check((((du1 == 0u) && (ds1 == 0u)) && (dr1 == 0u)),
          "Mode 1 video clean (underrun=0 fifo_stall=0 recover=0)");

    // 5. Mode 2（FB 表示中）でも安全に Core 0 サブタスクが動き、描画が乱れないことを確認
    {
        const char *me = api->set_mode(SGX_MODE_TEXT_FB);
        check((me == NULL), "set_mode(2) for FB active test");
        api->wait_frames(3);
        sgx_video_info_t vm0, vm1;
        api->video_info((&vm0));

        bench_arg_t ba = {0u, 32u, 64u, 64u, 60u, 0u, 0u, api->sem_new(0, 1)};
        const uint64_t t0 = api->us();
        sgx_task_t *t =
            api->task_create_core0(bench_worker, (&ba), 4096, false, "c0fb");
        const uint32_t exp = mandel_rows(0u, 32u, 64u, 64u, 60u);
        if (ba.done_sem)
            (void)api->sem_take(ba.done_sem, 5000000u);
        if (t)
            (void)api->task_join(t, 5000000u);
        const uint64_t dt = ((api->us() - t0));
        if (ba.done_sem)
            api->sem_free(ba.done_sem);

        api->wait_frames(2);
        api->video_info((&vm1));
        const uint32_t du2 = ((vm1.underrun - vm0.underrun));
        const uint32_t ds2 = ((vm1.fifo_stall - vm0.fifo_stall));
        const uint32_t dr2 = ((vm1.recover - vm0.recover));
        snprintf(
            b, sizeof b,
            "  Mode 2 (FB on): c0fb=%lu us, video delta underrun=%lu fifo_stall=%lu recover=%lu\n",
            (unsigned long)dt, (unsigned long)du2, (unsigned long)ds2,
            (unsigned long)dr2);
        say(b);
        check(((t != NULL) && (ba.out == exp)),
              "Core 0 subtask (PSRAM stack) completed accurately in Mode 2");
        check((((du2 == 0u) && (ds2 == 0u)) && (dr2 == 0u)),
              "Mode 2 video clean (underrun=0 fifo_stall=0 recover=0)");
    }

    (void)api->set_mode(orig_mode);

    snprintf(b, sizeof b, "C0TEST RESULT: %s %u/%u\n",
             ((n_ok == n_all) ? "PASS" : "FAIL"), n_ok, n_all);
    say(b);
    return (((n_ok == n_all) ? 0 : 1));
}
