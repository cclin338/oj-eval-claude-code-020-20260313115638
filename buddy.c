#include "buddy.h"
#define NULL ((void *)0)

#define MAX_RANK 16
#define PAGE_SIZE (4 * 1024)

// Free list for each rank - using linked list embedded in free blocks
typedef struct free_block {
    struct free_block *next;
} free_block_t;

static free_block_t *free_lists[MAX_RANK + 1];
static void *memory_start;
static int total_pages;

// Track the rank of each allocated block (0 means not allocated)
static char page_ranks[1 << 16]; // Max 65536 pages for 16 ranks

// Helper function to get page index from pointer
static int get_page_index(void *p) {
    if (p == NULL || p < memory_start) return -1;
    long offset = (char*)p - (char*)memory_start;
    if (offset < 0 || offset % PAGE_SIZE != 0) return -1;
    int idx = offset / PAGE_SIZE;
    if (idx >= total_pages) return -1;
    return idx;
}

// Helper function to get pointer from page index
static void *get_page_ptr(int idx) {
    return (char*)memory_start + (long)idx * PAGE_SIZE;
}

// Helper function to calculate buddy page index
static int get_buddy_index(int page_index, int rank) {
    int block_size = (1 << (rank - 1)); // Number of pages in this rank
    return page_index ^ block_size;
}

// Add block to free list (at front)
static void add_to_free_list(void *p, int rank) {
    free_block_t *block = (free_block_t*)p;
    block->next = free_lists[rank];
    free_lists[rank] = block;
}

// Remove a specific block from free list
static int remove_from_free_list(void *p, int rank) {
    free_block_t **current = &free_lists[rank];
    while (*current != NULL) {
        if ((void*)*current == p) {
            *current = (*current)->next;
            return 0;
        }
        current = &((*current)->next);
    }
    return -1; // Not found
}

// Check if a block is in the free list
static int is_in_free_list(void *p, int rank) {
    free_block_t *current = free_lists[rank];
    while (current != NULL) {
        if ((void*)current == p) return 1;
        current = current->next;
    }
    return 0;
}

int init_page(void *p, int pgcount) {
    memory_start = p;
    total_pages = pgcount;

    // Initialize free lists
    for (int i = 0; i <= MAX_RANK; i++) {
        free_lists[i] = NULL;
    }

    // Initialize page ranks
    for (int i = 0; i < (1 << 16); i++) {
        page_ranks[i] = 0;
    }

    // Add initial blocks to free list, using largest possible blocks
    int current_page = 0;
    while (current_page < pgcount) {
        // Find largest rank that fits
        int best_rank = 1;
        int best_size = 1;
        for (int r = MAX_RANK; r >= 1; r--) {
            int size = (1 << (r - 1)); // Number of pages
            if (current_page + size <= pgcount) {
                best_rank = r;
                best_size = size;
                break;
            }
        }
        add_to_free_list(get_page_ptr(current_page), best_rank);
        current_page += best_size;
    }

    return OK;
}

void *alloc_pages(int rank) {
    // Validate rank
    if (rank < 1 || rank > MAX_RANK) {
        return ERR_PTR(-EINVAL);
    }

    // Find a free block of requested rank or larger
    int found_rank = -1;
    for (int r = rank; r <= MAX_RANK; r++) {
        if (free_lists[r] != NULL) {
            found_rank = r;
            break;
        }
    }

    if (found_rank == -1) {
        return ERR_PTR(-ENOSPC);
    }

    // Split blocks down to the requested rank
    while (found_rank > rank) {
        // Take a block from the current rank
        void *block = (void*)free_lists[found_rank];
        free_lists[found_rank] = free_lists[found_rank]->next;

        // Split into two buddies of rank (found_rank - 1)
        found_rank--;
        int half_size = (1 << (found_rank - 1)); // Pages in each half
        void *left_buddy = block;
        void *right_buddy = (char*)block + half_size * PAGE_SIZE;

        // Add both buddies to the lower rank list
        // Add right buddy first, then left buddy, so left buddy is at front
        // This ensures left-to-right allocation order
        add_to_free_list(right_buddy, found_rank);
        add_to_free_list(left_buddy, found_rank);
    }

    // Now allocate from the correct rank
    void *result = (void*)free_lists[rank];
    free_lists[rank] = free_lists[rank]->next;

    // Mark pages as allocated with this rank
    int page_index = get_page_index(result);
    page_ranks[page_index] = rank;

    return result;
}

int return_pages(void *p) {
    int page_index = get_page_index(p);
    if (page_index < 0) {
        return -EINVAL;
    }

    // Check if this page is actually allocated
    int rank = page_ranks[page_index];
    if (rank == 0) {
        return -EINVAL;
    }

    // Clear the allocation
    page_ranks[page_index] = 0;

    // Try to merge with buddy repeatedly
    while (rank < MAX_RANK) {
        int block_size = (1 << (rank - 1));
        int buddy_page_index = get_buddy_index(page_index, rank);

        // Check if buddy is valid and within bounds
        if (buddy_page_index < 0 || buddy_page_index >= total_pages) {
            break;
        }

        // Check if buddy is free (in the free list for this rank)
        void *buddy_ptr = get_page_ptr(buddy_page_index);
        if (!is_in_free_list(buddy_ptr, rank)) {
            break;
        }

        // Remove buddy from free list
        remove_from_free_list(buddy_ptr, rank);

        // Merge: the merged block starts at the lower address
        if (buddy_page_index < page_index) {
            page_index = buddy_page_index;
            p = buddy_ptr;
        }

        rank++;
    }

    // Add merged block to appropriate free list
    add_to_free_list(p, rank);

    return OK;
}

int query_ranks(void *p) {
    int page_index = get_page_index(p);
    if (page_index < 0) {
        return -EINVAL;
    }

    // If the page is allocated, return its rank
    if (page_ranks[page_index] != 0) {
        return page_ranks[page_index];
    }

    // If not allocated, find which free block it belongs to
    // Check from largest rank down to find the containing block
    for (int r = MAX_RANK; r >= 1; r--) {
        int block_size = (1 << (r - 1));
        // Calculate the start of the block this page would be in
        int block_start = (page_index / block_size) * block_size;
        void *block_ptr = get_page_ptr(block_start);

        if (is_in_free_list(block_ptr, r)) {
            return r;
        }
    }

    return -EINVAL;
}

int query_page_counts(int rank) {
    if (rank < 1 || rank > MAX_RANK) {
        return -EINVAL;
    }

    int count = 0;
    free_block_t *current = free_lists[rank];
    while (current != NULL) {
        count++;
        current = current->next;
    }

    return count;
}
