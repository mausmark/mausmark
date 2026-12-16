// Effective core clock in GHz, read before and after each stream and HTML
// sample. On Apple silicon the performance cluster's clock moves between a
// few levels with load from other processes, holding each for seconds, and a
// 250 ms sample usually sees only one; this reading says which.
//
// A dependent chain of single-cycle adds, kept by an empty asm barrier the
// compiler cannot see through: eight adds per iteration, one per cycle on a
// core that issues one dependent ALU op per cycle. It identifies clock levels;
// it is not a calibrated frequency. Median of seven ~0.5 ms readings.
//
// `clock-probe <ms>` first keeps the core busy for that long, so a run does not
// begin on a cluster that has dropped its clock while idle.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define ITERATIONS 250000
#define READINGS 7

static double now_seconds(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return (double)time.tv_sec + (double)time.tv_nsec * 1e-9;
}

#define STEP x += 1; __asm__ volatile("" : "+r"(x));

static int compare(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

int main(int argc, char **argv) {
  double readings[READINGS];
  uint64_t x = 0;
  double spin = argc > 1 ? strtod(argv[1], NULL) / 1000.0 : 0;
  for (double until = now_seconds() + spin; now_seconds() < until;) {
    for (int i = 0; i < 1000; i++) { STEP }
  }
  for (int reading = 0; reading < READINGS; reading++) {
    double started = now_seconds();
    for (int i = 0; i < ITERATIONS; i++) { STEP STEP STEP STEP STEP STEP STEP STEP }
    readings[reading] = (double)ITERATIONS * 8 / (now_seconds() - started) / 1e9;
  }
  qsort(readings, READINGS, sizeof(double), compare);
  printf("{\"ghz\":%.3f,\"sink\":%llu}\n", readings[READINGS / 2], (unsigned long long)(x & 1));
  return 0;
}
