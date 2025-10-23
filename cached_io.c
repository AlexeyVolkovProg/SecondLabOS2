#define _GNU_SOURCE

#include "lab2.h"
#include "lfu_cache.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_SIZE 1024
#define MAX_OPEN_FILES 256

typedef struct FileMetadata {
  dev_t dev;
  ino_t inode;
  off_t offset;
  int fd;
} FileMetadata;


static LFUCache* global_cache = NULL;
static FileMetadata file_metadata[MAX_OPEN_FILES] = {0};


static void init_cache(void) {
  global_cache = lfu_cache_create(CACHE_SIZE);
}

static void* aligned_alloc_wrapper(size_t alignment, size_t size) {
  void* ptr;
  if (posix_memalign(&ptr, alignment, size) != 0) {
    return NULL;
  }
  return ptr;
}

static int get_file_key(int fd, dev_t* dev, ino_t* inode) {
  struct stat st;
  if (fstat(fd, &st) < 0) {
    return -1;
  }
  *dev = st.st_dev;
  *inode = st.st_ino;
  return 0;
}

static int register_fd(int fd) {
  dev_t dev;
  ino_t inode;
  
  if (get_file_key(fd, &dev, &inode) < 0) {
    return -1;
  }
  
  for (int i = 0; i < MAX_OPEN_FILES; i++) {
    if (file_metadata[i].fd == 0) {
      file_metadata[i].dev = dev;
      file_metadata[i].inode = inode;
      file_metadata[i].offset = 0;
      file_metadata[i].fd = fd;
      return 0;
    }
  }
  
  errno = EMFILE;
  return -1;
}

static int unregister_fd(int fd) {
  for (int i = 0; i < MAX_OPEN_FILES; i++) {
    if (file_metadata[i].fd == fd) {
      memset(&file_metadata[i], 0, sizeof(FileMetadata));
      return 0;
    }
  }
  errno = EBADF;
  return -1;
}

static FileMetadata* get_metadata(int fd) {
  for (int i = 0; i < MAX_OPEN_FILES; i++) {
    if (file_metadata[i].fd == fd) {
      return &file_metadata[i];
    }
  }
  return NULL;
}


int lab2_open(const char* path, int flags, int mode) {  
  int fd = open(path, flags | O_DIRECT, mode);
  if (fd < 0) {
    return -1;
  }
  
  if (register_fd(fd) < 0) {
    close(fd);
    return -1;
  }
  
  return fd;
}

int lab2_close(int fd) {  
  FileMetadata* metadata = get_metadata(fd);
  if (!metadata) {
    errno = EBADF;
    return -1;
  }
  
  pthread_mutex_lock(&global_cache->lock);
  
  if (lfu_cache_flush_file(global_cache, metadata->dev, metadata->inode) < 0) {
    pthread_mutex_unlock(&global_cache->lock);
    return -1;
  }
  
  lfu_cache_remove_file(global_cache, metadata->dev, metadata->inode);
  unregister_fd(fd);
  
  pthread_mutex_unlock(&global_cache->lock);
  
  fsync(fd);
  
  return close(fd);
}

ssize_t lab2_read(int fd, void* buf, size_t count) {  
  FileMetadata* metadata = get_metadata(fd);
  if (!metadata) {
    errno = EBADF;
    return -1;
  }
  
  pthread_mutex_lock(&global_cache->lock);
  
  off_t offset = metadata->offset;
  size_t bytes_read = 0;
  
  while (count > 0) {
    off_t block_offset = (offset / BLOCK_SIZE) * BLOCK_SIZE;
    size_t block_start = offset % BLOCK_SIZE;
    size_t to_read = BLOCK_SIZE - block_start;
    if (to_read > count) {
      to_read = count;
    }
    
    BlockKey key = {
      .dev = metadata->dev,
      .inode = metadata->inode,
      .block_offset = block_offset
    };
    
    CacheBlock* block = lfu_cache_get(global_cache, key);
    
    if (!block) {
      void* data = aligned_alloc_wrapper(BLOCK_SIZE, BLOCK_SIZE);
      if (!data) {
        pthread_mutex_unlock(&global_cache->lock);
        return bytes_read > 0 ? bytes_read : -1;
      }
      
      ssize_t read_result = pread(fd, data, BLOCK_SIZE, block_offset);
      if (read_result < 0) {
        free(data);
        pthread_mutex_unlock(&global_cache->lock);
        return -1;
      }
      
      if (read_result == 0) {
        free(data);
        break;
      }
      
      if (global_cache->size >= global_cache->capacity) {
        CacheBlock* evicted = lfu_cache_evict(global_cache);
        if (evicted) {
          free(evicted->data);
          free(evicted);
        }
      }
      
      block = lfu_cache_put(global_cache, key, data, false, fd);
      if (!block) {
        free(data);
        pthread_mutex_unlock(&global_cache->lock);
        return bytes_read > 0 ? bytes_read : -1;
      }
    }
    
    lfu_cache_increment_frequency(global_cache, block);
    lfu_cache_check_aging(global_cache);
    
    size_t available = BLOCK_SIZE - block_start;
    if (to_read > available) {
      to_read = available;
    }
    
    memcpy((uint8_t*)buf + bytes_read, (uint8_t*)block->data + block_start, to_read);
    
    bytes_read += to_read;
    count -= to_read;
    offset += to_read;
  }
  
  metadata->offset = offset;
  
  pthread_mutex_unlock(&global_cache->lock);
  
  return bytes_read;
}

ssize_t lab2_write(int fd, const void* buf, size_t count) {  
  FileMetadata* metadata = get_metadata(fd);
  if (!metadata) {
    errno = EBADF;
    return -1;
  }
  
  pthread_mutex_lock(&global_cache->lock);
  
  off_t offset = metadata->offset;
  size_t bytes_written = 0;
  
  while (count > 0) {
    off_t block_offset = (offset / BLOCK_SIZE) * BLOCK_SIZE;
    size_t block_start = offset % BLOCK_SIZE;
    size_t to_write = BLOCK_SIZE - block_start;
    if (to_write > count) {
      to_write = count;
    }
    
    BlockKey key = {
      .dev = metadata->dev,
      .inode = metadata->inode,
      .block_offset = block_offset
    };
    
    CacheBlock* block = lfu_cache_get(global_cache, key);
    
    if (!block) {
      void* data = aligned_alloc_wrapper(BLOCK_SIZE, BLOCK_SIZE);
      if (!data) {
        pthread_mutex_unlock(&global_cache->lock);
        return bytes_written > 0 ? bytes_written : -1;
      }
      
      // Если записываем не целый блок, нужно сначала прочитать существующие данные
      bool need_read = (block_start != 0) || (to_write != BLOCK_SIZE);
      
      if (need_read) {
        ssize_t read_result = pread(fd, data, BLOCK_SIZE, block_offset);
        if (read_result < 0 && errno != EINVAL) {
          // Реальная ошибка чтения (не EOF)
          free(data);
          pthread_mutex_unlock(&global_cache->lock);
          return bytes_written > 0 ? bytes_written : -1;
        }
        
        // Если прочитали меньше блока или ошибка EOF, заполняем остаток нулями
        if (read_result < BLOCK_SIZE) {
          size_t read_bytes = (read_result > 0) ? read_result : 0;
          memset((uint8_t*)data + read_bytes, 0, BLOCK_SIZE - read_bytes);
        }
      } else {
        // Перезаписываем целый блок - читать не нужно
        memset(data, 0, BLOCK_SIZE);
      }
      
      if (global_cache->size >= global_cache->capacity) {
        CacheBlock* evicted = lfu_cache_evict(global_cache);
        if (evicted) {
          free(evicted->data);
          free(evicted);
        }
      }
      
      block = lfu_cache_put(global_cache, key, data, false, fd);
      if (!block) {
        free(data);
        pthread_mutex_unlock(&global_cache->lock);
        return bytes_written > 0 ? bytes_written : -1;
      }
    }
    
    memcpy((uint8_t*)block->data + block_start, (uint8_t*)buf + bytes_written, to_write);
    
    lfu_cache_mark_dirty(block);
    lfu_cache_increment_frequency(global_cache, block);
    lfu_cache_check_aging(global_cache);
    
    bytes_written += to_write;
    count -= to_write;
    offset += to_write;
  }
  
  metadata->offset = offset;
  
  pthread_mutex_unlock(&global_cache->lock);
  
  return bytes_written;
}

off_t lab2_lseek(int fd, off_t offset, int whence) {
  FileMetadata* metadata = get_metadata(fd);
  if (!metadata) {
    errno = EBADF;
    return -1;
  }
  
  off_t new_offset;
  
  switch (whence) {
    case SEEK_SET:
      new_offset = offset;
      break;
      
    case SEEK_CUR:
      new_offset = metadata->offset + offset;
      break;
      
    case SEEK_END: {
      struct stat st;
      if (fstat(fd, &st) < 0) {
        return -1;
      }
      new_offset = st.st_size + offset;
      break;
    }
    
    default:
      errno = EINVAL;
      return -1;
  }
  
  if (new_offset < 0) {
    errno = EINVAL;
    return -1;
  }
  
  metadata->offset = new_offset;
  return new_offset;
}

int lab2_fsync(int fd) {  
  FileMetadata* metadata = get_metadata(fd);
  if (!metadata) {
    errno = EBADF;
    return -1;
  }
  
  pthread_mutex_lock(&global_cache->lock);
  
  int result = lfu_cache_flush_file(global_cache, metadata->dev, metadata->inode);
  
  pthread_mutex_unlock(&global_cache->lock);
  
  if (result < 0) {
    return -1;
  }
  
  return fsync(fd);
}