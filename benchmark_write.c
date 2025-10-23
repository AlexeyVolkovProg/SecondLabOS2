#define _GNU_SOURCE
#include "lab2.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TEST_FILE_SIZE (100 * 1024 * 1024) // 100 MB
#define BLOCK_SIZE 4096
#define NUM_BLOCKS (TEST_FILE_SIZE / BLOCK_SIZE)

typedef struct {
  double sequential_write_mbps;
  double random_write_mbps;
  double sequential_read_mbps;
  double random_read_mbps;
} BenchmarkResults;

static double get_time_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

static void fill_random_data(void *buf, size_t size) {
  unsigned char *ptr = buf;
  for (size_t i = 0; i < size; i++) {
    ptr[i] = rand() % 256;
  }
}

static BenchmarkResults benchmark_lfu_cache(const char *filename) {
  BenchmarkResults results = {0};
  void *buffer = aligned_alloc(BLOCK_SIZE, BLOCK_SIZE);
  fill_random_data(buffer, BLOCK_SIZE);

  // ПОСЛЕДОВАТЕЛЬНАЯ ЗАПИСЬ
  printf("LFU Cache: Sequential write...\n");
  int fd = lab2_open(filename, O_CREAT | O_RDWR | O_TRUNC, 0644);
  if (fd < 0) {
    perror("lab2_open");
    free(buffer);
    return results;
  }

  double start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    if (lab2_write(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      perror("lab2_write sequential");
      break;
    }
  }
  lab2_fsync(fd);
  double elapsed = get_time_ms() - start;
  results.sequential_write_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  lab2_close(fd);

  // СЛУЧАЙНАЯ ЗАПИСЬ
  printf("LFU Cache: Random write...\n");
  fd = lab2_open(filename, O_RDWR, 0644);
  if (fd < 0) {
    perror("lab2_open");
    free(buffer);
    return results;
  }

  srand(42);
  start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    off_t offset = (rand() % NUM_BLOCKS) * BLOCK_SIZE;
    lab2_lseek(fd, offset, SEEK_SET);
    if (lab2_write(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      perror("lab2_write random");
      break;
    }
  }
  lab2_fsync(fd);
  elapsed = get_time_ms() - start;
  results.random_write_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  lab2_close(fd);

  // ===== ПОСЛЕДОВАТЕЛЬНОЕ ЧТЕНИЕ =====
  printf("LFU Cache: Sequential read...\n");
  fd = lab2_open(filename, O_RDONLY, 0644);
  if (fd < 0) {
    perror("lab2_open");
    free(buffer);
    return results;
  }

  start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    if (lab2_read(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      break;
    }
  }
  elapsed = get_time_ms() - start;
  results.sequential_read_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  lab2_close(fd);

  // СЛУЧАЙНОЕ ЧТЕНИЕ
  printf("LFU Cache: Random read...\n");
  fd = lab2_open(filename, O_RDONLY, 0644);
  if (fd < 0) {
    perror("lab2_open");
    free(buffer);
    return results;
  }

  srand(42);
  start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    off_t offset = (rand() % NUM_BLOCKS) * BLOCK_SIZE;
    lab2_lseek(fd, offset, SEEK_SET);
    if (lab2_read(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      break;
    }
  }
  elapsed = get_time_ms() - start;
  results.random_read_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  lab2_close(fd);
  free(buffer);

  return results;
}

static BenchmarkResults benchmark_os_cache(const char *filename) {
  BenchmarkResults results = {0};
  void *buffer = malloc(BLOCK_SIZE);
  fill_random_data(buffer, BLOCK_SIZE);

  // ПОСЛЕДОВАТЕЛЬНАЯ ЗАПИСЬ
  printf("OS Cache: Sequential write...\n");
  int fd = open(filename, O_CREAT | O_RDWR | O_TRUNC, 0644);
  if (fd < 0) {
    perror("open");
    free(buffer);
    return results;
  }

  double start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    if (write(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      perror("write sequential");
      break;
    }
  }
  fsync(fd);
  double elapsed = get_time_ms() - start;
  results.sequential_write_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  close(fd);

  // СЛУЧАЙНАЯ ЗАПИСЬ
  printf("OS Cache: Random write...\n");
  fd = open(filename, O_RDWR, 0644);
  if (fd < 0) {
    perror("open");
    free(buffer);
    return results;
  }

  srand(42);
  start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    off_t offset = (rand() % NUM_BLOCKS) * BLOCK_SIZE;
    lseek(fd, offset, SEEK_SET);
    if (write(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      perror("write random");
      break;
    }
  }
  fsync(fd);
  elapsed = get_time_ms() - start;
  results.random_write_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  close(fd);

  // ПОСЛЕДОВАТЕЛЬНОЕ ЧТЕНИЕ
  printf("OS Cache: Sequential read...\n");
  fd = open(filename, O_RDONLY, 0644);
  if (fd < 0) {
    perror("open");
    free(buffer);
    return results;
  }

  start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    if (read(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      break;
    }
  }
  elapsed = get_time_ms() - start;
  results.sequential_read_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  close(fd);

  // СЛУЧАЙНОЕ ЧТЕНИЕ
  printf("OS Cache: Random read...\n");
  fd = open(filename, O_RDONLY, 0644);
  if (fd < 0) {
    perror("open");
    free(buffer);
    return results;
  }

  srand(42);
  start = get_time_ms();
  for (int i = 0; i < NUM_BLOCKS; i++) {
    off_t offset = (rand() % NUM_BLOCKS) * BLOCK_SIZE;
    lseek(fd, offset, SEEK_SET);
    if (read(fd, buffer, BLOCK_SIZE) != BLOCK_SIZE) {
      break;
    }
  }
  elapsed = get_time_ms() - start;
  results.random_read_mbps =
      (TEST_FILE_SIZE / (1024.0 * 1024.0)) / (elapsed / 1000.0);

  close(fd);
  free(buffer);

  return results;
}

static void print_results(const char *name, BenchmarkResults results) {
  printf("\n=== %s ===\n", name);
  printf("Sequential Write: %.2f MB/s\n", results.sequential_write_mbps);
  printf("Random Write:     %.2f MB/s\n", results.random_write_mbps);
  printf("Sequential Read:  %.2f MB/s\n", results.sequential_read_mbps);
  printf("Random Read:      %.2f MB/s\n", results.random_read_mbps);
}

int main(int argc, char *argv[]) {
  const char *test_file_lfu = "benchmark_lfu.dat";
  const char *test_file_os = "benchmark_os.dat";

  printf("Disk Benchmark\n");
  printf("File size: %d MB\n", TEST_FILE_SIZE / (1024 * 1024));
  printf("Block size: %d bytes\n", BLOCK_SIZE);
  printf("Number of blocks: %d\n\n", NUM_BLOCKS);

  printf("Testing LFU Cache...\n");
  BenchmarkResults lfu_results = benchmark_lfu_cache(test_file_lfu);

  // Очистка кэшей ОС перед следующим тестом
  sync();
  system("echo 3 > /proc/sys/vm/drop_caches 2>/dev/null");

  printf("\nTesting OS Cache...\n");
  BenchmarkResults os_results = benchmark_os_cache(test_file_os);

  print_results("LFU Cache Results", lfu_results);
  print_results("OS Cache Results", os_results);

  printf("\n=== Comparison (LFU vs OS) ===\n");
  printf("Sequential Write: %.2fx\n",
         lfu_results.sequential_write_mbps / os_results.sequential_write_mbps);
  printf("Random Write:     %.2fx\n",
         lfu_results.random_write_mbps / os_results.random_write_mbps);
  printf("Sequential Read:  %.2fx\n",
         lfu_results.sequential_read_mbps / os_results.sequential_read_mbps);
  printf("Random Read:      %.2fx\n",
         lfu_results.random_read_mbps / os_results.random_read_mbps);

  unlink(test_file_lfu);
  unlink(test_file_os);

  return 0;
}