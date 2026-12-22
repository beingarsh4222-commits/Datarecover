// Independent read-only ext2/ext3/ext4 parser: superblock, group descriptors,
// inodes, extent trees and block maps, directories (including deleted names
// left in directory slack), and the jbd2 journal, whose older copies of inode
// tables are used to rebuild the block lists of deleted files.
#pragma once
#include "../io/device.hpp"
#include "types.hpp"

namespace arsh {

struct Ext4Super {
    uint32_t block_size = 0;
    uint64_t blocks = 0;
    uint32_t first_data_block = 0;
    uint32_t blocks_per_group = 0;
    uint32_t inodes_per_group = 0;
    uint32_t inodes_count = 0;
    uint32_t inode_size = 128;
    uint32_t desc_size = 32;
    uint32_t incompat = 0, ro_compat = 0, compat = 0;
    uint32_t journal_inode = 0;
    std::string label;
    uint64_t groups() const { return (blocks - first_data_block + blocks_per_group - 1) / blocks_per_group; }
};

Ext4Super parse_ext4_super(const uint8_t* sb, size_t len); // sb = the 1024 bytes at volume offset 1024
FsScanResult scan_ext4(BlockDevice& volume, const ProgressFn& progress);

} // namespace arsh
