/*
 * LAPJV 稠密矩阵线性分配算法
 * 移植自 Ben Strasser 的 C 实现，调整为标准 C++，无外部依赖。
 */
 #include "Lapjv.h"
 #include <cstdlib>
 #include <cstring>
 #include <cfloat>
 #include <algorithm>
 
 #define NEW(ptr, type, n)  do { (ptr) = static_cast<type*>(malloc((n)*sizeof(type))); } while(0)
 #define FREE(ptr)          do { free(ptr); (ptr) = nullptr; } while(0)
 #define SWAP_INDICES(a, b) do { int_t _t = (a); (a) = (b); (b) = _t; } while(0)
 
 /* ── 列规约 ─────────────────────────────────────────────────────────────── */
 static int_t _ccrrt_dense(uint_t n, cost_t *cost[],
                             int_t *free_rows, int_t *x, int_t *y, cost_t *v) {
     boolean *unique;
     NEW(unique, boolean, n);
 
     for (uint_t i = 0; i < n; i++) { x[i] = -1; v[i] = LAPJV_LARGE; y[i] = 0; }
     for (uint_t i = 0; i < n; i++) {
         for (uint_t j = 0; j < n; j++) {
             const cost_t c = cost[i][j];
             if (c < v[j]) { v[j] = c; y[j] = static_cast<int_t>(i); }
         }
     }
     memset(unique, LAPJV_TRUE, n);
     { int_t j = static_cast<int_t>(n);
       do {
           j--;
           const int_t i = y[j];
           if (x[i] < 0) x[i] = j;
           else { unique[i] = LAPJV_FALSE; y[j] = -1; }
       } while (j > 0); }
 
     int_t n_free = 0;
     for (uint_t i = 0; i < n; i++) {
         if (x[i] < 0) { free_rows[n_free++] = static_cast<int_t>(i); }
         else if (unique[i]) {
             const int_t j = x[i];
             cost_t mn = LAPJV_LARGE;
             for (uint_t j2 = 0; j2 < n; j2++) {
                 if (j2 == static_cast<uint_t>(j)) continue;
                 cost_t c = cost[i][j2] - v[j2];
                 if (c < mn) mn = c;
             }
             v[j] -= mn;
         }
     }
     FREE(unique);
     return n_free;
 }
 
 /* ── 增广行规约 ──────────────────────────────────────────────────────────── */
 static int_t _carr_dense(uint_t n, cost_t *cost[], uint_t n_free,
                           int_t *free_rows, int_t *x, int_t *y, cost_t *v) {
     uint_t current = 0, rr_cnt = 0;
     int_t  new_free = 0;
     while (current < n_free) {
         rr_cnt++;
         const int_t fi = free_rows[current++];
         int_t  j1 = 0, j2 = -1;
         cost_t v1 = cost[fi][0] - v[0], v2 = LAPJV_LARGE;
         for (uint_t j = 1; j < n; j++) {
             cost_t c = cost[fi][j] - v[j];
             if (c < v2) {
                 if (c >= v1) { v2 = c; j2 = static_cast<int_t>(j); }
                 else { v2 = v1; v1 = c; j2 = j1; j1 = static_cast<int_t>(j); }
             }
         }
         int_t  i0       = y[j1];
         cost_t v1_new   = v[j1] - (v2 - v1);
         bool   v1_lower = (v1_new < v[j1]);
         if (rr_cnt < current * n) {
             if (v1_lower) v[j1] = v1_new;
             else if (i0 >= 0 && j2 >= 0) { j1 = j2; i0 = y[j2]; }
             if (i0 >= 0) {
                 if (v1_lower) free_rows[--current] = i0;
                 else          free_rows[new_free++]  = i0;
             }
         } else {
             if (i0 >= 0) free_rows[new_free++] = i0;
         }
         x[fi] = j1; y[j1] = fi;
     }
     return new_free;
 }
 
 /* ── 找最小 d 列 ──────────────────────────────────────────────────────────── */
 static uint_t _find_dense(uint_t n, uint_t lo, cost_t *d, int_t *cols, int_t * /*y*/) {
     uint_t hi = lo + 1;
     cost_t mind = d[cols[lo]];
     for (uint_t k = hi; k < n; k++) {
         int_t j = cols[k];
         if (d[j] <= mind) {
             if (d[j] < mind) { hi = lo; mind = d[j]; }
             cols[k] = cols[hi]; cols[hi++] = j;
         }
     }
     return hi;
 }
 
 /* ── 扫描 ─────────────────────────────────────────────────────────────────── */
 static int_t _scan_dense(uint_t n, cost_t *cost[], uint_t *plo, uint_t *phi,
                           cost_t *d, int_t *cols, int_t *pred, int_t *y, cost_t *v) {
     uint_t lo = *plo, hi = *phi;
     while (lo != hi) {
         const int_t j  = cols[lo++];
         const int_t i  = y[j];
         const cost_t mind = d[j];
         const cost_t h = cost[i][j] - v[j] - mind;
         for (uint_t k = hi; k < n; k++) {
             int_t j2 = cols[k];
             cost_t cred = cost[i][j2] - v[j2] - h;
             if (cred < d[j2]) {
                 d[j2]    = cred;
                 pred[j2] = i;
                 if (cred == mind) {
                     if (y[j2] < 0) { *plo = lo; *phi = hi; return j2; }
                     cols[k] = cols[hi]; cols[hi++] = j2;
                 }
             }
         }
     }
     *plo = lo; *phi = hi;
     return -1;
 }
 
 /* ── Dijkstra 最短路 ─────────────────────────────────────────────────────── */
 static int_t _find_path_dense(uint_t n, cost_t *cost[], int_t start,
                                 int_t *y, cost_t *v, int_t *pred) {
     uint_t lo = 0, hi = 0;
     int_t  final_j = -1, n_ready = 0;
     int_t  *cols; cost_t *d;
     NEW(cols, int_t,   n);
     NEW(d,    cost_t,  n);
 
     for (uint_t i = 0; i < n; i++) {
         cols[i] = static_cast<int_t>(i);
         pred[i] = start;
         d[i]    = cost[start][i] - v[i];
     }
     while (final_j == -1) {
         if (lo == hi) {
             n_ready = static_cast<int_t>(lo);
             hi = _find_dense(n, lo, d, cols, y);
             for (uint_t k = lo; k < hi; k++)
                 if (y[cols[k]] < 0) { final_j = cols[k]; break; }
         }
         if (final_j == -1)
             final_j = _scan_dense(n, cost, &lo, &hi, d, cols, pred, y, v);
     }
     { const cost_t mind = d[cols[lo]];
       for (int_t k = 0; k < n_ready; k++) v[cols[k]] += d[cols[k]] - mind; }
     FREE(cols); FREE(d);
     return final_j;
 }
 
 /* ── 增广 ────────────────────────────────────────────────────────────────── */
 static int_t _ca_dense(uint_t n, cost_t *cost[], uint_t n_free,
                         int_t *free_rows, int_t *x, int_t *y, cost_t *v) {
     int_t *pred;
     NEW(pred, int_t, n);
     for (int_t *pfi = free_rows; pfi < free_rows + n_free; pfi++) {
         int_t i = -1;
         int_t j = _find_path_dense(n, cost, *pfi, y, v, pred);
         uint_t k = 0;
         while (i != *pfi) {
             i    = pred[j];
             y[j] = i;
             SWAP_INDICES(j, x[i]);
             if (++k >= n) break;
         }
     }
     FREE(pred);
     return 0;
 }
 
 /* ── 入口 ────────────────────────────────────────────────────────────────── */
 int lapjv_internal(uint_t n, cost_t *cost[], int_t *x, int_t *y) {
     int_t  *free_rows; cost_t *v;
     NEW(free_rows, int_t,   n);
     NEW(v,         cost_t,  n);
 
     int_t n_free = _ccrrt_dense(n, cost, free_rows, x, y, v);
     for (int pass = 0; n_free > 0 && pass < 2; pass++)
         n_free = _carr_dense(n, cost, static_cast<uint_t>(n_free), free_rows, x, y, v);
     if (n_free > 0)
         _ca_dense(n, cost, static_cast<uint_t>(n_free), free_rows, x, y, v);
 
     FREE(free_rows); FREE(v);
     return 0;
 }
 