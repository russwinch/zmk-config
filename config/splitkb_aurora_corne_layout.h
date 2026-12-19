/*
 * The Aurora Corne's key order: CORNE(outer keys, thumbs' outer keys, the 34
 * core keys) lists them as the board numbers its positions (the picture in
 * splitkb_aurora_corne_layout.dtsi). Used by that file, and by the shared
 * dongle (src/shared_dongle.c), which builds its table of the board's
 * positions from it, so the two can't drift apart.
 */
#pragma once

// O_xx: the outer columns (left top/home/bottom, right top/home/bottom)
#define CORNE(O_LT, O_LH, O_LB, O_RT, O_RH, O_RB, X_LT, X_RT, k00, k01, k02, k03, k04, k05, k06, k07, k08, k09, k10, k11, k12, k13, k14, k15, k16, k17, k18, k19, k20, k21, k22, k23, k24, k25, k26, k27, k28, k29, k30, k31, k32, k33) \
    O_LT k00 k01 k02 k03 k04  k05 k06 k07 k08 k09 O_RT \
    O_LH k10 k11 k12 k13 k14  k15 k16 k17 k18 k19 O_RH \
    O_LB k20 k21 k22 k23 k24  k25 k26 k27 k28 k29 O_RB \
               X_LT k30 k31  k32 k33 X_RT
