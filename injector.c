#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <libgen.h>

#define SECTOR_SIZE 512
#define INODE_SIZE 128
#define INODES_PER_BLOCK (512 / INODE_SIZE)
#define PTRS_PER_BLOCK (SECTOR_SIZE / sizeof(uint32_t))
#define INODE_DIRECT 12
#define TAG_LEN 12
#define MAX_TAGS 3

typedef struct {
    uint32_t magic;
    uint32_t block_size;
    uint64_t total_blocks;
    uint32_t inode_count;
    uint32_t bitmap_start;
    uint32_t inode_start;
    uint32_t data_start;
} __attribute__((packed)) superblock_t;

typedef struct {
    uint32_t size;    
    uint32_t direct[INODE_DIRECT]; 
    uint32_t single_indirect;
    uint32_t double_indirect;
    uint32_t triple_indirect;
    uint8_t  type;         
    char main_tag[TAG_LEN];
    char tags[MAX_TAGS][TAG_LEN];
    uint8_t unused[15];
} __attribute__((packed)) inode_t;

struct dirent {
    uint32_t inode;
    char name[28];
};

FILE* disk = NULL;
superblock_t g_superblock;
uint8_t* block_bitmap = NULL;
uint8_t* inode_bitmap = NULL;
uint32_t block_bitmap_sectors = 0;
uint32_t inode_bitmap_sectors = 0;

// --- SOUBOROVÉ I/O PRO LINUX ---
void block_read(uint32_t lba, uint8_t* buf) {
    fseek(disk, lba * SECTOR_SIZE, SEEK_SET);
    fread(buf, 1, SECTOR_SIZE, disk);
}

void block_write(uint32_t lba, const uint8_t* buf) {
    fseek(disk, lba * SECTOR_SIZE, SEEK_SET);
    fwrite(buf, 1, SECTOR_SIZE, disk);
}

static void zero_block(uint32_t lba) {
    uint8_t zbuf[SECTOR_SIZE] = {0};
    block_write(lba, zbuf);
}

// --- BITMAPY A ALOKACE ---
int get_block_bitmap_bit(uint32_t idx) {
    if (idx >= g_superblock.total_blocks) return 1;
    uint32_t byte_off = idx / 8;
    return (block_bitmap[byte_off] >> (idx % 8)) & 1;
}

void set_block_bitmap_bit(uint32_t idx) {
    if (idx >= g_superblock.total_blocks) return;
    uint32_t byte_off = idx / 8;
    block_bitmap[byte_off] |= (1 << (idx % 8));
}

int alloc_block() {
    uint32_t start_idx = 1;
    if (g_superblock.magic == 0x5A4C534A && g_superblock.data_start > 1) {
        start_idx = g_superblock.data_start;
    }
    for (uint32_t i = start_idx; i < g_superblock.total_blocks; i++) {
        if (!get_block_bitmap_bit(i)) {
            set_block_bitmap_bit(i);
            return (int)i;
        }
    }
    printf("ERROR: Disk je plny (zadne volne bloky)\n");
    return 0;
}

int alloc_inode() {
    for (uint32_t i = 0; i < g_superblock.inode_count; i++) {
        if (!(inode_bitmap[i / 8] & (1 << (i % 8)))) {
            inode_bitmap[i / 8] |= (1 << (i % 8));
            return (int)i;
        }
    }
    printf("ERROR: Nejsou volne inody\n");
    return -1;
}

// --- INODY ---
void read_inode(int idx, inode_t* inode) {
    uint8_t buf[SECTOR_SIZE];
    uint32_t block = g_superblock.inode_start + idx / INODES_PER_BLOCK;
    uint32_t offset = (idx % INODES_PER_BLOCK) * INODE_SIZE;
    block_read(block, buf);
    memcpy(inode, buf + offset, sizeof(inode_t));
}

void write_inode(int idx, inode_t* inode) {
    uint8_t buf[SECTOR_SIZE];
    uint32_t block = g_superblock.inode_start + idx / INODES_PER_BLOCK;
    uint32_t offset = (idx % INODES_PER_BLOCK) * INODE_SIZE;
    block_read(block, buf);
    memcpy(buf + offset, inode, sizeof(inode_t));
    block_write(block, buf);
}

// --- PLNOKRVNÝ GET_PHYSICAL_BLOCK Z TVÉHO FS.C ---
uint32_t get_physical_block(uint32_t inode_idx, inode_t* node, uint32_t logical_idx, int do_alloc) {
    uint32_t ptrs[PTRS_PER_BLOCK];
    
    // DIRECT BLOCKS
    if (logical_idx < INODE_DIRECT) {
        if (node->direct[logical_idx] == 0 && do_alloc) {
            node->direct[logical_idx] = alloc_block();
            write_inode(inode_idx, node);
        }
        return node->direct[logical_idx];
    }
    logical_idx -= INODE_DIRECT;

    // SINGLE INDIRECT
    if (logical_idx < PTRS_PER_BLOCK) {
        if (node->single_indirect == 0 && do_alloc) {
            node->single_indirect = alloc_block();
            zero_block(node->single_indirect);
            write_inode(inode_idx, node);
        }
        if (node->single_indirect == 0) return 0;
        
        block_read(node->single_indirect, (uint8_t*)ptrs);
        if (ptrs[logical_idx] == 0 && do_alloc) {
            ptrs[logical_idx] = alloc_block();
            block_write(node->single_indirect, (uint8_t*)ptrs);
        }
        return ptrs[logical_idx];
    }
    logical_idx -= PTRS_PER_BLOCK;

    // DOUBLE INDIRECT
    uint32_t double_limit = PTRS_PER_BLOCK * PTRS_PER_BLOCK;
    if (logical_idx < double_limit) {
        if (node->double_indirect == 0 && do_alloc) {
            node->double_indirect = alloc_block();
            zero_block(node->double_indirect);
            write_inode(inode_idx, node);
        }
        if (node->double_indirect == 0) return 0;
        
        uint32_t l1_idx = logical_idx / PTRS_PER_BLOCK;
        uint32_t l2_idx = logical_idx % PTRS_PER_BLOCK;
        
        block_read(node->double_indirect, (uint8_t*)ptrs);
        if (ptrs[l1_idx] == 0 && do_alloc) {
            ptrs[l1_idx] = alloc_block();
            zero_block(ptrs[l1_idx]);
            block_write(node->double_indirect, (uint8_t*)ptrs);
        }
        if (ptrs[l1_idx] == 0) return 0;
        
        uint32_t data_ptrs[PTRS_PER_BLOCK];
        block_read(ptrs[l1_idx], (uint8_t*)data_ptrs);
        if (data_ptrs[l2_idx] == 0 && do_alloc) {
            data_ptrs[l2_idx] = alloc_block();
            block_write(ptrs[l1_idx], (uint8_t*)data_ptrs);
        }
        return data_ptrs[l2_idx];
    }
    logical_idx -= double_limit;
    
    // TRIPLE INDIRECT
    uint32_t triple_limit = PTRS_PER_BLOCK * PTRS_PER_BLOCK * PTRS_PER_BLOCK;
    if (logical_idx < triple_limit) {
        if (node->triple_indirect == 0 && do_alloc) {
            node->triple_indirect = alloc_block();
            zero_block(node->triple_indirect);
            write_inode(inode_idx, node);
        }
        if (node->triple_indirect == 0) return 0;
        
        uint32_t l1_idx = logical_idx / (PTRS_PER_BLOCK * PTRS_PER_BLOCK);
        uint32_t rem    = logical_idx % (PTRS_PER_BLOCK * PTRS_PER_BLOCK);
        uint32_t l2_idx = rem / PTRS_PER_BLOCK;
        uint32_t l3_idx = rem % PTRS_PER_BLOCK;
        
        uint32_t l1_ptrs[PTRS_PER_BLOCK];
        block_read(node->triple_indirect, (uint8_t*)l1_ptrs);
        if (l1_ptrs[l1_idx] == 0 && do_alloc) {
            l1_ptrs[l1_idx] = alloc_block();
            zero_block(l1_ptrs[l1_idx]);
            block_write(node->triple_indirect, (uint8_t*)l1_ptrs);
        }
        if (l1_ptrs[l1_idx] == 0) return 0;

        uint32_t l2_ptrs[PTRS_PER_BLOCK];
        block_read(l1_ptrs[l1_idx], (uint8_t*)l2_ptrs);
        if (l2_ptrs[l2_idx] == 0 && do_alloc) {
            l2_ptrs[l2_idx] = alloc_block();
            zero_block(l2_ptrs[l2_idx]);
            block_write(l1_ptrs[l1_idx], (uint8_t*)l2_ptrs);
        }
        if (l2_ptrs[l2_idx] == 0) return 0;

        uint32_t l3_ptrs[PTRS_PER_BLOCK];
        block_read(l2_ptrs[l2_idx], (uint8_t*)l3_ptrs);
        if (l3_ptrs[l3_idx] == 0 && do_alloc) {
            l3_ptrs[l3_idx] = alloc_block();
            block_write(l2_ptrs[l2_idx], (uint8_t*)l3_ptrs);
        }
        
        return l3_ptrs[l3_idx];
    }
    return 0;
}

// --- ADRESÁŘE ---
int dir_add(uint32_t dir_inode_id, inode_t* dir, const char* name, uint32_t inode_idx) {
    uint8_t buf[SECTOR_SIZE];
    int entries_per_block = SECTOR_SIZE / sizeof(struct dirent);
    for (uint32_t b = 0; b < 1024; b++) {
        uint32_t lba = get_physical_block(dir_inode_id, dir, b, 1);
        if (lba == 0) return -1;
        block_read(lba, buf);
        struct dirent* entries = (struct dirent*)buf;
        for (int i = 0; i < entries_per_block; i++) {
            if (entries[i].inode == 0) { 
                entries[i].inode = inode_idx;
                strncpy(entries[i].name, name, sizeof(entries[i].name) - 1);
                entries[i].name[sizeof(entries[i].name) - 1] = '\0';
                block_write(lba, buf);
                uint32_t new_size = (b + 1) * SECTOR_SIZE;
                if (new_size > dir->size) {
                    dir->size = new_size;
                    write_inode(dir_inode_id, dir);
                }
                return 0; 
            }
        }    
    }
    return -1;
}

// --- HLAVNÍ LOGIKA INJECTORU ---
int main(int argc, char** argv) {
    if (argc != 3) {
        printf("Pouziti: %s <cesta_k_host_souboru> <cesta_k_disk.img>\n", argv[0]);
        return 1;
    }

    const char* host_file_path = argv[1];
    const char* img_file_path = argv[2];
    char* filename = basename((char*)host_file_path);

    FILE* host_file = fopen(host_file_path, "rb");
    if (!host_file) {
        printf("Chyba: Nelze otevrit soubor k importu: %s\n", host_file_path);
        return 1;
    }

    disk = fopen(img_file_path, "r+b");
    if (!disk) {
        printf("Chyba: Nelze otevrit disk image: %s\n", img_file_path);
        fclose(host_file);
        return 1;
    }

    uint8_t sb_buf[SECTOR_SIZE];
    block_read(0, sb_buf);
    memcpy(&g_superblock, sb_buf, sizeof(superblock_t));

    if (g_superblock.magic != 0x5A4C534A) {
        printf("Chyba: Neplatny format disku (spatny magic number). Preformátuj disk v QEMU!\n");
        fclose(host_file); fclose(disk); return 1;
    }

    uint32_t block_bitmap_bytes_calc = (uint32_t)((g_superblock.total_blocks + 7) / 8);
    block_bitmap_sectors = (block_bitmap_bytes_calc + SECTOR_SIZE - 1) / SECTOR_SIZE;
    inode_bitmap_sectors = ((g_superblock.inode_count + 7) / 8 + SECTOR_SIZE - 1) / SECTOR_SIZE;

    block_bitmap = calloc(block_bitmap_sectors, SECTOR_SIZE);
    inode_bitmap = calloc(inode_bitmap_sectors, SECTOR_SIZE);

    for (uint32_t i = 0; i < block_bitmap_sectors; i++) block_read(g_superblock.bitmap_start + i, block_bitmap + i * SECTOR_SIZE);
    for (uint32_t i = 0; i < inode_bitmap_sectors; i++) block_read(g_superblock.bitmap_start + block_bitmap_sectors + i, inode_bitmap + i * SECTOR_SIZE);

    int new_inode_idx = alloc_inode();
    if (new_inode_idx < 0) return 1;

    inode_t new_file;
    memset(&new_file, 0, sizeof(inode_t));
    new_file.type = 1; // 1 = File
    strncpy(new_file.main_tag, "injected", TAG_LEN);

    uint8_t buffer[SECTOR_SIZE];
    size_t bytes_read;
    uint32_t offset = 0;
    
    printf("Kopiruji %s do inodu %d...\n", filename, new_inode_idx);

    while ((bytes_read = fread(buffer, 1, SECTOR_SIZE, host_file)) > 0) {
        uint32_t block_index = offset / SECTOR_SIZE;
        
        uint32_t phys_block = get_physical_block(new_inode_idx, &new_file, block_index, 1);
        
        // KRITICKÁ POJISTKA: Pokud dojde místo nebo nastane chyba, zastavit!
        if (phys_block == 0) {
            printf("FATAL ERROR: get_physical_block vratil 0 pro blok dat! Zastavuji zapis (disk plny nebo chyba).\n");
            break;
        }

        if (bytes_read < SECTOR_SIZE) {
            memset(buffer + bytes_read, 0, SECTOR_SIZE - bytes_read); 
        }
        
        block_write(phys_block, buffer);
        offset += bytes_read;
    }
    
    new_file.size = offset;
    write_inode(new_inode_idx, &new_file);

    // Přidání do Root adresáře (Inode 0)
    inode_t root_dir;
    read_inode(0, &root_dir);
    dir_add(0, &root_dir, filename, new_inode_idx);

    // Uložení bitmap zpět
    for (uint32_t i = 0; i < block_bitmap_sectors; i++) block_write(g_superblock.bitmap_start + i, block_bitmap + i * SECTOR_SIZE);
    for (uint32_t i = 0; i < inode_bitmap_sectors; i++) block_write(g_superblock.bitmap_start + block_bitmap_sectors + i, inode_bitmap + i * SECTOR_SIZE);

    printf("Hotovo! Soubor uspesne zapsan. Velikost: %u bajtu.\n", new_file.size);

    free(block_bitmap);
    free(inode_bitmap);
    fclose(host_file);
    fclose(disk);

    return 0;
}
