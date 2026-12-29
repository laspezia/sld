// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <assert.h>
#include <stddef.h>
#include <string.h>

#include "hash-ops.h"

/* The length of the list is chosen by whoever sends the block, so there is no copy of it on the stack: only one waiting hash on every level.
   The leaves are the first hashes as they are and the rest in pairs, so that there is a power of two of them. */
void tree_hash(const char (*hashes)[HASH_SIZE], size_t count, char *root_hash) {
  char waiting[8 * sizeof(size_t)][2][HASH_SIZE];
  char node[HASH_SIZE];
  size_t leaves = 1;
  size_t single, leaf, level;
  assert(count > 0);
  while (leaves < count - leaves) {
    leaves *= 2;
  }
  if (count == 1) {
    memcpy(root_hash, hashes, HASH_SIZE);
    return;
  }
  single = 2 * leaves - count;
  for (leaf = 0; leaf < leaves; ++leaf) {
    if (leaf < single) {
      memcpy(node, hashes[leaf], HASH_SIZE);
    } else {
      cn_fast_hash(hashes[2 * leaf - single], 2 * HASH_SIZE, node);
    }
    for (level = 0; (leaf >> level) & 1; ++level) {
      memcpy(waiting[level][1], node, HASH_SIZE);
      cn_fast_hash(waiting[level], 2 * HASH_SIZE, node);
    }
    memcpy(waiting[level][0], node, HASH_SIZE);
  }
  memcpy(root_hash, node, HASH_SIZE);
}

size_t tree_depth(size_t count) {
  size_t i;
  size_t depth = 0;
  assert(count > 0);
  for (i = sizeof(size_t) << 2; i > 0; i >>= 1) {
    if (count >> i > 0) {
      count >>= i;
      depth += i;
    }
  }
  return depth;
}

void tree_hash_from_branch(const char (*branch)[HASH_SIZE], size_t depth, const char *leaf, const void *path, char *root_hash) {
  if (depth == 0) {
    memcpy(root_hash, leaf, HASH_SIZE);
  } else {
    char buffer[2][HASH_SIZE];
    int from_leaf = 1;
    char *leaf_path, *branch_path;
    while (depth > 0) {
      --depth;
      if (path && (((const char *) path)[depth >> 3] & (1 << (depth & 7))) != 0) {
        leaf_path = buffer[1];
        branch_path = buffer[0];
      } else {
        leaf_path = buffer[0];
        branch_path = buffer[1];
      }
      if (from_leaf) {
        memcpy(leaf_path, leaf, HASH_SIZE);
        from_leaf = 0;
      } else {
        cn_fast_hash(buffer, 2 * HASH_SIZE, leaf_path);
      }
      memcpy(branch_path, branch[depth], HASH_SIZE);
    }
    cn_fast_hash(buffer, 2 * HASH_SIZE, root_hash);
  }
}
