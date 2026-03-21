#pragma once

/*
 * LAPJV（Jonker-Volgenant 算法）线性分配问题求解
 *
 * 移植自 C++ 参考实现，无外部依赖。
 * 本实现针对 ByteTrack 场景（稠密方阵，float 代价）。
 *
 * 用法：
 *   int n = 3;
 *   float* cost[n];    // 每行指向 cost[n] 数组
 *   int rowsol[n], colsol[n];
 *   lapjv_internal(n, cost, rowsol, colsol);
 *   // rowsol[i] = 行 i 分配到的列
 *   // colsol[j] = 列 j 分配到的行
 */

typedef float    cost_t;
typedef int      int_t;
typedef unsigned uint_t;
typedef char     boolean;

#define LAPJV_TRUE  1
#define LAPJV_FALSE 0
#define LAPJV_LARGE 1e9f

int lapjv_internal(uint_t n, cost_t *cost[], int_t *rowsol, int_t *colsol);
