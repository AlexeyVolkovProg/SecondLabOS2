#ifndef LFU_CACHE_H
#define LFU_CACHE_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define BLOCK_SIZE 4096           // Размер блока данных (4 КБ)
#define MAX_FREQUENCY 255         // Максимальная частота использования блока
#define AGING_THRESHOLD 1000      // Количество операций до запуска aging
#define FREQUENCY_DECAY 2         // На сколько уменьшать частоту при aging


/**
 * Ключ для идентификации блока в кэше
 * Уникально идентифицирует блок по файлу и смещению
 */
typedef struct {
  dev_t dev;           // Идентификатор устройства файла
  ino_t inode;         // Номер inode файла
  off_t block_offset;  // Смещение блока в файле (кратно BLOCK_SIZE)
} BlockKey;

/**
 * Узел в хеш-таблице (для разрешения коллизий методом цепочек)
 */
typedef struct HashNode {
  BlockKey key;              // Ключ блока
  void* value;               // Указатель на CacheBlock
  struct HashNode* next;     // Следующий узел в цепочке (при коллизии)
} HashNode;

/**
 * Хеш-таблица для быстрого поиска блоков O(1)
 */
typedef struct HashMap {
  HashNode** buckets;  // Массив bucket-ов (цепочек)
  size_t size;         // Размер таблицы (количество bucket-ов)
  size_t count;        // Текущее количество элементов
} HashMap;


/**
 * Блок в кэше
 * Хранит данные блока и метаинформацию для LFU алгоритма
 */
typedef struct CacheBlock {
  BlockKey key;                        // Ключ блока
  void* data;                          // Указатель на выровненные данные
  uint8_t frequency;                   // Частота использования (1-255)
  bool is_dirty;                       // Флаг: true если блок изменен
  int fd;                              // Файловый дескриптор для записи
  
  // Для двусвязного списка внутри frequency bucket
  struct CacheBlock* prev;             // Предыдущий блок в списке
  struct CacheBlock* next;             // Следующий блок в списке
  struct FrequencyBucket* bucket;      // Bucket, в котором находится блок
} CacheBlock;

/**
 * Bucket для одного уровня частоты
 * Содержит двусвязный список всех блоков с данной частотой
 */
typedef struct FrequencyBucket {
  uint8_t frequency;           // Частота этого bucket-а
  CacheBlock* head;            // Первый блок в списке
  CacheBlock* tail;            // Последний блок в списке
  size_t count;                // Количество блоков в списке
  
  struct FrequencyBucket* prev;
  struct FrequencyBucket* next;
} FrequencyBucket;

/**
 * Главная структура LFU кэша
 */
typedef struct LFUCache {
  HashMap* block_map;                           // Хеш-таблица
  FrequencyBucket* min_freq_bucket;             // Bucket с минимальной частотой
  FrequencyBucket* freq_buckets[MAX_FREQUENCY]; // Массив всех bucket-ов
  
  size_t capacity;                              // Максимальный размер кэша
  size_t size;                                  // Текущий размер кэша
  uint64_t operation_count;                     // Счетчик операций для aging
  
  pthread_mutex_t lock;                         // Мьютекс для потокобезопасности
} LFUCache;


/**
 * FNV-1a хеш-функция
 */
static inline uint64_t hashmap_hash_key(BlockKey key, size_t table_size) {
  uint64_t hash = 14695981039346656037ULL;
  const uint64_t fnv_prime = 1099511628211ULL;
  
  uint8_t* bytes = (uint8_t*)&key.dev;
  for (size_t i = 0; i < sizeof(key.dev); i++) {
    hash ^= bytes[i];
    hash *= fnv_prime;
  }
  
  bytes = (uint8_t*)&key.inode;
  for (size_t i = 0; i < sizeof(key.inode); i++) {
    hash ^= bytes[i];
    hash *= fnv_prime;
  }
  
  bytes = (uint8_t*)&key.block_offset;
  for (size_t i = 0; i < sizeof(key.block_offset); i++) {
    hash ^= bytes[i];
    hash *= fnv_prime;
  }
  
  return hash % table_size;
}

static inline bool hashmap_key_equals(BlockKey a, BlockKey b) {
  return a.dev == b.dev && 
         a.inode == b.inode && 
         a.block_offset == b.block_offset;
}

static inline HashMap* hashmap_create(size_t size) {
  HashMap* map = malloc(sizeof(HashMap));
  if (!map) return NULL;
  
  map->buckets = calloc(size, sizeof(HashNode*));
  if (!map->buckets) {
    free(map);
    return NULL;
  }
  
  map->size = size;
  map->count = 0;
  return map;
}

static inline void hashmap_destroy(HashMap* map) {
  if (!map) return;
  
  for (size_t i = 0; i < map->size; i++) {
    HashNode* node = map->buckets[i];
    while (node) {
      HashNode* next = node->next;
      free(node);
      node = next;
    }
  }
  
  free(map->buckets);
  free(map);
}

static inline bool hashmap_insert(HashMap* map, BlockKey key, void* value) {
  if (!map || !value) return false;
  
  uint64_t index = hashmap_hash_key(key, map->size);
  
  HashNode* node = map->buckets[index];
  while (node) {
    if (hashmap_key_equals(node->key, key)) {
      node->value = value;
      return true;
    }
    node = node->next;
  }
  
  HashNode* new_node = malloc(sizeof(HashNode));
  if (!new_node) return false;
  
  new_node->key = key;
  new_node->value = value;
  new_node->next = map->buckets[index];
  map->buckets[index] = new_node;
  map->count++;
  
  return true;
}

static inline void* hashmap_get(HashMap* map, BlockKey key) {
  if (!map) return NULL;
  
  uint64_t index = hashmap_hash_key(key, map->size);
  HashNode* node = map->buckets[index];
  
  while (node) {
    if (hashmap_key_equals(node->key, key)) {
      return node->value;
    }
    node = node->next;
  }
  
  return NULL;
}

static inline bool hashmap_remove(HashMap* map, BlockKey key) {
  if (!map) return false;
  
  uint64_t index = hashmap_hash_key(key, map->size);
  HashNode* node = map->buckets[index];
  HashNode* prev = NULL;
  
  while (node) {
    if (hashmap_key_equals(node->key, key)) {
      if (prev) {
        prev->next = node->next;
      } else {
        map->buckets[index] = node->next;
      }
      
      free(node);
      map->count--;
      return true;
    }
    
    prev = node;
    node = node->next;
  }
  
  return false;
}

// LFU CACHE: ФУНКЦИИ ДЛЯ РАБОТЫ С FREQUENCY BUCKETS
static inline FrequencyBucket* lfu_create_bucket(uint8_t frequency) {
  FrequencyBucket* bucket = calloc(1, sizeof(FrequencyBucket));
  if (!bucket) return NULL;
  
  bucket->frequency = frequency;
  bucket->head = NULL;
  bucket->tail = NULL;
  bucket->count = 0;
  bucket->prev = NULL;
  bucket->next = NULL;
  
  return bucket;
}

static inline void lfu_add_block_to_bucket(FrequencyBucket* bucket, CacheBlock* block) {
  block->bucket = bucket;
  block->next = NULL;
  block->prev = bucket->tail;
  
  if (bucket->tail) {
    bucket->tail->next = block;
  } else {
    bucket->head = block;
  }
  
  bucket->tail = block;
  bucket->count++;
}

static inline void lfu_remove_block_from_bucket(CacheBlock* block) {
  FrequencyBucket* bucket = block->bucket;
  if (!bucket) return;
  
  if (block->prev) {
    block->prev->next = block->next;
  } else {
    bucket->head = block->next;
  }
  
  if (block->next) {
    block->next->prev = block->prev;
  } else {
    bucket->tail = block->prev;
  }
  
  bucket->count--;
  
  block->bucket = NULL;
  block->prev = NULL;
  block->next = NULL;
}

static inline void lfu_destroy_bucket(LFUCache* cache, FrequencyBucket* bucket) {
  if (!bucket || bucket->count > 0) return;
  
  if (cache->min_freq_bucket == bucket) {
    cache->min_freq_bucket = NULL;
    for (int i = bucket->frequency + 1; i <= MAX_FREQUENCY; i++) {
      if (cache->freq_buckets[i] && cache->freq_buckets[i]->count > 0) {
        cache->min_freq_bucket = cache->freq_buckets[i];
        break;
      }
    }
  }
  
  cache->freq_buckets[bucket->frequency] = NULL;
  free(bucket);
}

static inline void lfu_move_block_to_bucket(LFUCache* cache, CacheBlock* block, 
                                             uint8_t new_frequency) {
  if (new_frequency > MAX_FREQUENCY) {
    new_frequency = MAX_FREQUENCY;
  }
  
  FrequencyBucket* old_bucket = block->bucket;
  
  if (old_bucket) {
    lfu_remove_block_from_bucket(block);
    
    if (old_bucket->count == 0) {
      lfu_destroy_bucket(cache, old_bucket);
    }
  }
  
  FrequencyBucket* new_bucket = cache->freq_buckets[new_frequency];
  if (!new_bucket) {
    new_bucket = lfu_create_bucket(new_frequency);
    if (!new_bucket) return;
    cache->freq_buckets[new_frequency] = new_bucket;
  }
  
  lfu_add_block_to_bucket(new_bucket, block);
  block->frequency = new_frequency;
  
  if (!cache->min_freq_bucket || new_frequency < cache->min_freq_bucket->frequency) {
    cache->min_freq_bucket = new_bucket;
  }
}

// ============================================================================
// LFU CACHE: ОСНОВНЫЕ ФУНКЦИИ
// ============================================================================

static inline LFUCache* lfu_cache_create(size_t capacity) {
  LFUCache* cache = calloc(1, sizeof(LFUCache));
  if (!cache) return NULL;
  
  cache->block_map = hashmap_create(capacity * 2);
  if (!cache->block_map) {
    free(cache);
    return NULL;
  }
  
  cache->capacity = capacity;
  cache->size = 0;
  cache->operation_count = 0;
  cache->min_freq_bucket = NULL;
  
  pthread_mutex_init(&cache->lock, NULL);
  
  return cache;
}

static inline void lfu_cache_destroy(LFUCache* cache) {
  if (!cache) return;
  
  pthread_mutex_lock(&cache->lock);
  
  for (int i = 0; i <= MAX_FREQUENCY; i++) {
    FrequencyBucket* bucket = cache->freq_buckets[i];
    if (!bucket) continue;
    
    CacheBlock* block = bucket->head;
    while (block) {
      CacheBlock* next = block->next;
      free(block->data);
      free(block);
      block = next;
    }
    
    free(bucket);
  }
  
  hashmap_destroy(cache->block_map);
  
  pthread_mutex_unlock(&cache->lock);
  pthread_mutex_destroy(&cache->lock);
  
  free(cache);
}

static inline CacheBlock* lfu_cache_get(LFUCache* cache, BlockKey key) {
  if (!cache) return NULL;
  return hashmap_get(cache->block_map, key);
}

static inline CacheBlock* lfu_cache_put(LFUCache* cache, BlockKey key, 
                                        void* data, bool is_dirty, int fd) {
  if (!cache || !data) return NULL;
  
  CacheBlock* existing = hashmap_get(cache->block_map, key);
  if (existing) {
    memcpy(existing->data, data, BLOCK_SIZE);
    existing->is_dirty = is_dirty;
    existing->fd = fd;
    return existing;
  }
  
  CacheBlock* block = calloc(1, sizeof(CacheBlock));
  if (!block) return NULL;
  
  block->key = key;
  block->data = data;
  block->frequency = 1;
  block->is_dirty = is_dirty;
  block->fd = fd;
  
  if (!hashmap_insert(cache->block_map, key, block)) {
    free(block);
    return NULL;
  }
  
  lfu_move_block_to_bucket(cache, block, 1);
  
  cache->size++;
  cache->operation_count++;
  
  return block;
}

static inline bool lfu_cache_remove(LFUCache* cache, BlockKey key) {
  if (!cache) return false;
  
  CacheBlock* block = hashmap_get(cache->block_map, key);
  if (!block) return false;
  
  lfu_remove_block_from_bucket(block);
  if (block->bucket && block->bucket->count == 0) {
    lfu_destroy_bucket(cache, block->bucket);
  }
  
  hashmap_remove(cache->block_map, key);
  
  free(block->data);
  free(block);
  
  cache->size--;
  return true;
}

static inline void lfu_cache_increment_frequency(LFUCache* cache, CacheBlock* block) {
  if (!cache || !block) return;
  
  uint8_t new_freq = block->frequency + 1;
  if (new_freq > MAX_FREQUENCY) {
    new_freq = MAX_FREQUENCY;
  }
  
  if (new_freq != block->frequency) {
    lfu_move_block_to_bucket(cache, block, new_freq);
  }
  
  cache->operation_count++;
}

static inline void lfu_cache_mark_dirty(CacheBlock* block) {
  if (block) {
    block->is_dirty = true;
  }
}

/**
 * Вытеснение блока из кэша (без callback)
 * Блок хранит fd, поэтому может сам записаться на диск
 */
static inline CacheBlock* lfu_cache_evict(LFUCache* cache) {
  if (!cache || cache->size == 0) return NULL;
  
  FrequencyBucket* bucket = cache->min_freq_bucket;
  if (!bucket || !bucket->head) return NULL;
  
  // Приоритет чистым блокам
  CacheBlock* victim = NULL;
  CacheBlock* current = bucket->head;
  
  while (current) {
    if (!current->is_dirty) {
      victim = current;
      break;
    }
    current = current->next;
  }
  
  if (!victim) {
    victim = bucket->head;
  }
  
  // Если блок dirty, сбрасываем на диск
  if (victim->is_dirty) {
    if (pwrite(victim->fd, victim->data, BLOCK_SIZE, victim->key.block_offset) < 0) {
      return NULL;
    }
  }
  
  BlockKey key = victim->key;
  
  lfu_remove_block_from_bucket(victim);
  if (bucket->count == 0) {
    lfu_destroy_bucket(cache, bucket);
  }
  
  hashmap_remove(cache->block_map, key);
  
  cache->size--;
  
  return victim;
}

static inline void lfu_cache_aging(LFUCache* cache) {
  if (!cache) return;
  
  for (int freq = MAX_FREQUENCY; freq > 0; freq--) {
    FrequencyBucket* bucket = cache->freq_buckets[freq];
    if (!bucket) continue;
    
    CacheBlock* block = bucket->head;
    while (block) {
      CacheBlock* next = block->next;
      
      uint8_t new_freq = (block->frequency > FREQUENCY_DECAY) 
                         ? (block->frequency - FREQUENCY_DECAY) 
                         : 1;
      
      if (new_freq != block->frequency) {
        lfu_move_block_to_bucket(cache, block, new_freq);
      }
      
      block = next;
    }
  }
  
  cache->operation_count = 0;
}

/**
 * Сброс всех dirty блоков файла
 */
static inline int lfu_cache_flush_file(LFUCache* cache, dev_t dev, ino_t inode) {
  if (!cache) return -1;
  
  for (int i = 0; i <= MAX_FREQUENCY; i++) {
    FrequencyBucket* bucket = cache->freq_buckets[i];
    if (!bucket) continue;
    
    CacheBlock* block = bucket->head;
    while (block) {
      if (block->key.dev == dev && block->key.inode == inode && block->is_dirty) {
        if (pwrite(block->fd, block->data, BLOCK_SIZE, block->key.block_offset) < 0) {
          return -1;
        }
        block->is_dirty = false;
      }
      block = block->next;
    }
  }
  
  return 0;
}

static inline void lfu_cache_remove_file(LFUCache* cache, dev_t dev, ino_t inode) {
  if (!cache) return;
  
  for (int i = 0; i <= MAX_FREQUENCY; i++) {
    FrequencyBucket* bucket = cache->freq_buckets[i];
    if (!bucket) continue;
    
    CacheBlock* block = bucket->head;
    while (block) {
      CacheBlock* next = block->next;
      
      if (block->key.dev == dev && block->key.inode == inode) {
        lfu_cache_remove(cache, block->key);
      }
      
      block = next;
    }
  }
}

static inline void lfu_cache_check_aging(LFUCache* cache) {
  if (!cache) return;
  
  if (cache->operation_count >= AGING_THRESHOLD) {
    lfu_cache_aging(cache);
  }
}

#endif