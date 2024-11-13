// SPDX-License-Identifier: BSD-3-Clause
#include <sys/mman.h>
#include <unistd.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include "osmem.h"
#include "block_meta.h"

#define META_BLOCK_SIZE align(sizeof(struct block_meta))
#define ALIGNMENT 8
#define PREALLOC_SIZE 0x20000
#define PAGE_SIZE (4 * 1024)
#define USE_PREALLOCATE 0

struct block_meta *heap_start = NULL;
static size_t global_threshold = 128 * 1024;

static size_t align(size_t size) {
    return ((size + ALIGNMENT - 1) / ALIGNMENT) * ALIGNMENT;
}

bool is_heap_empty(){
    if(heap_start == NULL) {
        return true;
    }
    return false;
}

void coalesce(struct block_meta *current) {
    while (current != NULL) {
        if (current->status == STATUS_FREE) {
            while (current->next != NULL) {
                if (current->next->status != STATUS_FREE) {
                    break;
                }
                struct block_meta *next_block = current->next;
                current->size += sizeof(struct block_meta) + next_block->size;
                current->next = next_block->next;
                if (current->next != NULL) {
                    current->next->prev = current;
                }
            }
        }
        current = current->next;
    }
}

struct block_meta *find_fit(size_t size) {
    struct block_meta *current = heap_start;
    struct block_meta *best_fit = NULL;
    size_t min_diff = SIZE_MAX;

    while (current != NULL) {
        if (current->status == STATUS_FREE && current->size >= size) {
            size_t diff = current->size - size;
            if (diff < min_diff) {
                min_diff = diff;
                best_fit = current;
            }
        }
        current = current->next;
    }
    return best_fit;
}

struct block_meta *get_last_block() {
    struct block_meta *current = heap_start;
    if (current == NULL) {
        return NULL;
    }
    while (current->next != NULL) {
        current = current->next;
    }
    return current;
}

struct block_meta *add_block(size_t size) {
    struct block_meta *new_block;

    new_block = sbrk(size + sizeof(struct block_meta));
    if (new_block == (void *)-1) {
        return NULL;
    }
    new_block->status = STATUS_ALLOC;
    new_block->size = size;        

    if (is_heap_empty()) {
        heap_start = new_block;
    } else {
        struct block_meta *last = get_last_block();
        last->next = new_block;
        new_block->prev = last;
        last = new_block;
    }
    return new_block;
}

void split_block(struct block_meta *block, size_t size) {
    if (block->size > align(size) + sizeof(struct block_meta)) {
        struct block_meta *new_block = (struct block_meta *)((char *)block + sizeof(struct block_meta) + align(size));
        new_block->size = block->size - align(size) - sizeof(struct block_meta);
        new_block->status = STATUS_FREE;
        new_block->prev = block;
        new_block->next = block->next;

        if (new_block->next != NULL) {
            new_block->next->prev = new_block;
        }

        block->next = new_block;
        block->size = size;
    }
}

void initialize_heap() {
    if(is_heap_empty()){
        void *prealloc = sbrk(PREALLOC_SIZE);
        if (prealloc != (void *)-1) {
            heap_start = (struct block_meta *)prealloc;
            heap_start->size = PREALLOC_SIZE - sizeof(struct block_meta);
            heap_start->status = STATUS_FREE;
            heap_start->prev = NULL;
            heap_start->next = NULL;
        }
    }
}

void *os_malloc(size_t size) {
    if (size == 0) {
        return NULL;
    }

    size_t aligned_size = align(size);

    coalesce(heap_start);

    struct block_meta *block = find_fit(aligned_size);

    if (block != NULL) {
        if (block->size > align(size) + sizeof(struct block_meta)){
            split_block(block, aligned_size);
        }
        block->status = STATUS_ALLOC;
        return (void *)(block + 1);
    }

    if (aligned_size + sizeof(struct block_meta) >= global_threshold) {
        block = mmap(NULL, aligned_size + sizeof(struct block_meta)
        , PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        block->size = aligned_size;
        block->status = STATUS_MAPPED;
        block->prev = NULL;
        block->next = NULL;
        return (void *)(block + 1);
    }
    initialize_heap();
    block = find_fit(aligned_size);
    if (block != NULL) {
        if (block->size > align(size) + sizeof(struct block_meta)){
            split_block(block, aligned_size);
        }
        block->status = STATUS_ALLOC;
        return (void *)(block + 1);
    }
    struct block_meta *last_block = get_last_block();
    if (last_block != NULL && last_block->status == STATUS_FREE) {
        size_t size_needed = aligned_size - last_block->size;
        if (size_needed > 0) {
            if (sbrk(size_needed) == (void *)-1) {
                return NULL;
            }
            last_block->size += size_needed;
        }
        last_block->status = STATUS_ALLOC;
        return (void *)(last_block + 1);
    }

    block = add_block(aligned_size);

    if (block == NULL) {
        return NULL;
    }

    return (void *)(block + 1);
}

void os_free(void *ptr) {
    if (ptr == NULL) {
        return;
    }

    struct block_meta *block = (struct block_meta *)((char *)ptr - META_BLOCK_SIZE);

    if (block->status == STATUS_MAPPED) {
        int ret = munmap(block, block->size + sizeof(struct block_meta));
    } else if (block->status == STATUS_ALLOC) {
        block->status = STATUS_FREE;
        coalesce(block);
    }
}

void *os_calloc(size_t nmemb, size_t size) {
    if (nmemb == 0 || size == 0) {
        return NULL;
    }

    size_t total_size = nmemb * size;
    void *ptr = os_malloc(total_size);
    if (ptr == NULL) {
        return NULL;
    }

    memset(ptr, 0, total_size);
    return ptr;
}

struct block_meta *extend_last(struct block_meta *block, size_t aligned_size){
    size_t size = aligned_size - block->size;
    if (sbrk(size) != (void *)-1){
        block->size += size;
    }
    return block;
}

struct block_meta *coalesce_block(struct block_meta *block, size_t aligned_size) {
    struct block_meta *current_block = block;

     if (current_block == get_last_block()) {
        current_block = extend_last(current_block, aligned_size);
        return current_block;
    }

    while (current_block->next != NULL && current_block->next->status == STATUS_FREE) {
        current_block->size += sizeof(struct block_meta) + current_block->next->size;
        current_block->next = current_block->next->next;
        if (current_block->next != NULL) {
            current_block->next->prev = current_block;
        }
        if (current_block->size > aligned_size) {
            split_block(current_block, aligned_size);
            return current_block;
        }else if(current_block->size == aligned_size){
            return current_block;
        }
    }

    return NULL;
}

void *realloc_block(void *ptr, struct block_meta *block, size_t size) {
    void *new_ptr = os_malloc(size);
    if (new_ptr == NULL) {
        return NULL;
    }
    size_t copy_size;
    if (block->size >= size) {
        copy_size = size;
    } else {
        copy_size = block->size;
    }
    char *src = (char *)ptr;
    char *dest = (char *)new_ptr;
    for (size_t i = 0; i < copy_size; i++) {
        dest[i] = src[i];
    }
    os_free(ptr);
    return new_ptr;
}

void *os_realloc(void *ptr, size_t size) {
    if (ptr == NULL) {
        return os_malloc(size);
    } else if (size == 0) {
        os_free(ptr);
        return NULL;
    } else {
    
    struct block_meta *block = (struct block_meta *)((char *)ptr - META_BLOCK_SIZE);
    if (block->status == STATUS_FREE) {
        return NULL;
    }

    coalesce(heap_start);

    size_t aligned_size = align(size);

    if (block->size >= aligned_size) {
        split_block(block, aligned_size);
        return ptr;
    } else if (block->status == STATUS_MAPPED || aligned_size >= global_threshold) {
        return realloc_block(ptr, block, size);
    } else {
        struct block_meta *block_expanded = coalesce_block(block, aligned_size);
        if (block_expanded != NULL) {
            return ptr;
        }
        return realloc_block(ptr, block, size);
    }
    }
}
