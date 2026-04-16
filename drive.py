import struct
import sys
import os

SECTOR_SIZE = 512
SUPERBLOCK_MAGIC = 0x5A4C534A
INODE_SIZE = 128
DIRENT_SIZE = 32
ROOT_INODE = 0

class COSDisk:
    def __init__(self, filepath):
        if not os.path.exists(filepath):
            raise FileNotFoundError(f"Disk image '{filepath}' not found.")
        
        self.file = open(filepath, "rb")
        self.sb = self._read_superblock()
        
    def _read_block(self, lba):
        self.file.seek(lba * SECTOR_SIZE)
        return self.file.read(SECTOR_SIZE)

    def _read_superblock(self):
        data = self._read_block(0)
        magic, block_size, total_blocks, inode_count, bitmap_start, inode_start, data_start = struct.unpack("<7I", data[:28])
        
        if magic != SUPERBLOCK_MAGIC:
            raise ValueError(f"Error: Invalid magic number! Found 0x{magic:08X}, expected 0x{SUPERBLOCK_MAGIC:08X}.")
            
        return {
            "magic": magic,
            "block_size": block_size,
            "total_blocks": total_blocks,
            "inode_count": inode_count,
            "bitmap_start": bitmap_start,
            "inode_start": inode_start,
            "data_start": data_start
        }

    def get_inode(self, inode_idx):
        inodes_per_block = SECTOR_SIZE // INODE_SIZE
        block_lba = self.sb["inode_start"] + (inode_idx // inodes_per_block)
        offset = (inode_idx % inodes_per_block) * INODE_SIZE
        
        data = self._read_block(block_lba)
        inode_data = data[offset : offset + 68]
        fields = struct.unpack("<2I 12I 3I", inode_data)
        
        return {
            "type": fields[0],
            "size": fields[1],
            "direct": fields[2:14],
            "single_indirect": fields[14],
            "double_indirect": fields[15],
            "triple_indirect": fields[16]
        }

    def ls(self):
        root = self.get_inode(ROOT_INODE)
        
        if root["type"] != 2:
            print("Error: Root inode is not a directory!")
            return

        print(f"{'INODE':<8} {'TYPE':<6} {'SIZE':<10} {'NAME'}")
        print("-" * 50)
        
        for lba in root["direct"]:
            if lba == 0:
                break
                
            block_data = self._read_block(lba)
            entries_per_block = SECTOR_SIZE // DIRENT_SIZE
            
            for i in range(entries_per_block):
                entry_data = block_data[i * DIRENT_SIZE : (i + 1) * DIRENT_SIZE]
                inode_idx, name_bytes = struct.unpack("<I28s", entry_data)
                
                if inode_idx != 0:
                    name = name_bytes.split(b'\x00', 1)[0].decode('utf-8', 'ignore')
                    child_inode = self.get_inode(inode_idx)
                    ftype = "DIR" if child_inode["type"] == 2 else "FILE"
                    print(f"{inode_idx:<8} {ftype:<6} {child_inode['size']:<10} {name}")

    def info(self):
        print("=== COS Filesystem Info ===")
        for key, value in self.sb.items():
            if key == "magic":
                print(f"{key:15}: 0x{value:08X}")
            else:
                print(f"{key:15}: {value}")

    def close(self):
        self.file.close()

def main():
    if len(sys.argv) < 2:
        print("Usage: python cos_disk.py <path_to_disk.img>")
        sys.exit(1)
        
    img_path = sys.argv[1]
    
    try:
        disk = COSDisk(img_path)
    except Exception as e:
        print(e)
        sys.exit(1)

    print(f"Connected to disk image: {img_path}")
    
    while True:
        try:
            cmd = input("cos-fs> ").strip().lower()
            if cmd in ["exit", "quit"]:
                break
            elif cmd == "ls":
                disk.ls()
            elif cmd == "info":
                disk.info()
            elif cmd == "help":
                print("Available commands: ls, info, help, exit")
            elif cmd != "":
                print("Unknown command. Try 'help'.")
        except KeyboardInterrupt:
            print()
            break

    disk.close()

if __name__ == "__main__":
    main()
