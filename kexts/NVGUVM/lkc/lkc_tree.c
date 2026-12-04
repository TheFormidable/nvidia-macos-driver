/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc trees (lkc_misc.h): the red-black tree interface of Linux's rbtree.h (the caller links a node where its search
// ended, then rb_insert_color rebalances) as the textbook algorithm (Cormen et al., chapter 13), and the radix tree
// interface nvidia-uvm uses as a sorted map on top of it. Written for lkc; no Linux code.
#include "lkc.h"

#define RB_RED   0ul
#define RB_BLACK 1ul

static inline struct rb_node *parent_of(const struct rb_node *n) { return (struct rb_node *)(n->__rb_parent_color & ~3ul); }
static inline bool is_black(const struct rb_node *n) { return !n || (n->__rb_parent_color & 1ul); }
static inline bool is_red(const struct rb_node *n) { return !is_black(n); }
static inline void set_parent(struct rb_node *n, struct rb_node *p)
{ n->__rb_parent_color = (unsigned long)p | (n->__rb_parent_color & 1ul); }
static inline void set_color(struct rb_node *n, unsigned long c)
{ n->__rb_parent_color = (n->__rb_parent_color & ~1ul) | c; }

// Put n where old was below old's parent (or at the root).
static void replace_child(struct rb_root *root, struct rb_node *parent, struct rb_node *old, struct rb_node *n)
{
    if (!parent) root->rb_node = n;
    else if (parent->rb_left == old) parent->rb_left = n;
    else parent->rb_right = n;
}

static void rotate_left(struct rb_root *root, struct rb_node *x)
{
    struct rb_node *y = x->rb_right, *p = parent_of(x);
    x->rb_right = y->rb_left;
    if (y->rb_left) set_parent(y->rb_left, x);
    set_parent(y, p);
    replace_child(root, p, x, y);
    y->rb_left = x;
    set_parent(x, y);
}

static void rotate_right(struct rb_root *root, struct rb_node *x)
{
    struct rb_node *y = x->rb_left, *p = parent_of(x);
    x->rb_left = y->rb_right;
    if (y->rb_right) set_parent(y->rb_right, x);
    set_parent(y, p);
    replace_child(root, p, x, y);
    y->rb_right = x;
    set_parent(x, y);
}

void rb_insert_color(struct rb_node *z, struct rb_root *root)
{
    set_color(z, RB_RED);
    struct rb_node *p;
    while ((p = parent_of(z)) && is_red(p)) {
        struct rb_node *g = parent_of(p);   // a red node is never the root, so g exists
        if (p == g->rb_left) {
            struct rb_node *u = g->rb_right;
            if (is_red(u)) {
                set_color(p, RB_BLACK); set_color(u, RB_BLACK); set_color(g, RB_RED);
                z = g;
                continue;
            }
            if (z == p->rb_right) { rotate_left(root, p); z = p; p = parent_of(z); }
            set_color(p, RB_BLACK); set_color(g, RB_RED);
            rotate_right(root, g);
        } else {
            struct rb_node *u = g->rb_left;
            if (is_red(u)) {
                set_color(p, RB_BLACK); set_color(u, RB_BLACK); set_color(g, RB_RED);
                z = g;
                continue;
            }
            if (z == p->rb_left) { rotate_right(root, p); z = p; p = parent_of(z); }
            set_color(p, RB_BLACK); set_color(g, RB_RED);
            rotate_left(root, g);
        }
    }
    set_color(root->rb_node, RB_BLACK);
}

// Rebalance after removing a black node: x (possibly NULL) took its place under parent.
static void erase_fixup(struct rb_root *root, struct rb_node *x, struct rb_node *parent)
{
    while (x != root->rb_node && is_black(x)) {
        if (x == parent->rb_left) {
            struct rb_node *w = parent->rb_right;
            if (is_red(w)) {
                set_color(w, RB_BLACK); set_color(parent, RB_RED);
                rotate_left(root, parent);
                w = parent->rb_right;
            }
            if (is_black(w->rb_left) && is_black(w->rb_right)) {
                set_color(w, RB_RED);
                x = parent;
                parent = parent_of(x);
            } else {
                if (is_black(w->rb_right)) {
                    set_color(w->rb_left, RB_BLACK); set_color(w, RB_RED);
                    rotate_right(root, w);
                    w = parent->rb_right;
                }
                set_color(w, parent->__rb_parent_color & 1ul);
                set_color(parent, RB_BLACK);
                if (w->rb_right) set_color(w->rb_right, RB_BLACK);
                rotate_left(root, parent);
                x = root->rb_node;
                break;
            }
        } else {
            struct rb_node *w = parent->rb_left;
            if (is_red(w)) {
                set_color(w, RB_BLACK); set_color(parent, RB_RED);
                rotate_right(root, parent);
                w = parent->rb_left;
            }
            if (is_black(w->rb_left) && is_black(w->rb_right)) {
                set_color(w, RB_RED);
                x = parent;
                parent = parent_of(x);
            } else {
                if (is_black(w->rb_left)) {
                    set_color(w->rb_right, RB_BLACK); set_color(w, RB_RED);
                    rotate_left(root, w);
                    w = parent->rb_left;
                }
                set_color(w, parent->__rb_parent_color & 1ul);
                set_color(parent, RB_BLACK);
                if (w->rb_left) set_color(w->rb_left, RB_BLACK);
                rotate_right(root, parent);
                x = root->rb_node;
                break;
            }
        }
    }
    if (x) set_color(x, RB_BLACK);
}

void rb_erase(struct rb_node *z, struct rb_root *root)
{
    struct rb_node *x, *xparent;
    bool removed_black;
    if (!z->rb_left || !z->rb_right) {
        // z has at most one child: splice it out
        x = z->rb_left ? z->rb_left : z->rb_right;
        xparent = parent_of(z);
        removed_black = is_black(z);
        if (x) set_parent(x, xparent);
        replace_child(root, xparent, z, x);
    } else {
        // y, z's successor (the leftmost of z's right subtree), takes z's place and color
        struct rb_node *y = z->rb_right;
        while (y->rb_left) y = y->rb_left;
        removed_black = is_black(y);
        x = y->rb_right;
        if (parent_of(y) == z) {
            xparent = y;
        } else {
            xparent = parent_of(y);
            xparent->rb_left = x;
            if (x) set_parent(x, xparent);
            y->rb_right = z->rb_right;
            set_parent(z->rb_right, y);
        }
        y->rb_left = z->rb_left;
        set_parent(z->rb_left, y);
        struct rb_node *zp = parent_of(z);
        replace_child(root, zp, z, y);
        y->__rb_parent_color = z->__rb_parent_color;   // z's parent and color
    }
    if (removed_black) erase_fixup(root, x, xparent);
}

void rb_replace_node(struct rb_node *victim, struct rb_node *n, struct rb_root *root)
{
    struct rb_node *p = parent_of(victim);
    *n = *victim;
    if (victim->rb_left) set_parent(victim->rb_left, n);
    if (victim->rb_right) set_parent(victim->rb_right, n);
    replace_child(root, p, victim, n);
}

struct rb_node *rb_first(const struct rb_root *root)
{
    struct rb_node *n = root->rb_node;
    if (n) while (n->rb_left) n = n->rb_left;
    return n;
}

struct rb_node *rb_last(const struct rb_root *root)
{
    struct rb_node *n = root->rb_node;
    if (n) while (n->rb_right) n = n->rb_right;
    return n;
}

struct rb_node *rb_next(const struct rb_node *n)
{
    if (RB_EMPTY_NODE(n)) return NULL;
    if (n->rb_right) {
        n = n->rb_right;
        while (n->rb_left) n = n->rb_left;
        return (struct rb_node *)n;
    }
    struct rb_node *p;
    while ((p = parent_of(n)) && n == p->rb_right) n = p;
    return p;
}

struct rb_node *rb_prev(const struct rb_node *n)
{
    if (RB_EMPTY_NODE(n)) return NULL;
    if (n->rb_left) {
        n = n->rb_left;
        while (n->rb_right) n = n->rb_right;
        return (struct rb_node *)n;
    }
    struct rb_node *p;
    while ((p = parent_of(n)) && n == p->rb_left) n = p;
    return p;
}

// --- radix tree: index -> item, one allocated node per item --------------------------------------------------------
struct lkc_radix_node { struct rb_node rb; unsigned long index; void *item; };

static struct lkc_radix_node *radix_find(const struct radix_tree_root *root, unsigned long index,
                                         struct rb_node ***link, struct rb_node **parent)
{
    struct rb_node **l = (struct rb_node **)&root->lkc_map.rb_node, *p = NULL;
    while (*l) {
        struct lkc_radix_node *e = rb_entry(*l, struct lkc_radix_node, rb);
        p = *l;
        if (index < e->index) l = &(*l)->rb_left;
        else if (index > e->index) l = &(*l)->rb_right;
        else return e;
    }
    if (link) *link = l;
    if (parent) *parent = p;
    return NULL;
}

int radix_tree_insert(struct radix_tree_root *root, unsigned long index, void *item)
{
    struct rb_node **link, *parent;
    if (radix_find(root, index, &link, &parent)) return -EEXIST;
    struct lkc_radix_node *e = kmalloc(sizeof(*e), root->gfp ? root->gfp : GFP_KERNEL);
    if (!e) return -ENOMEM;
    e->index = index;
    e->item = item;
    rb_link_node(&e->rb, parent, link);
    rb_insert_color(&e->rb, &root->lkc_map);
    return 0;
}

void *radix_tree_lookup(const struct radix_tree_root *root, unsigned long index)
{
    struct lkc_radix_node *e = radix_find(root, index, NULL, NULL);
    return e ? e->item : NULL;
}

void *radix_tree_delete(struct radix_tree_root *root, unsigned long index)
{
    struct lkc_radix_node *e = radix_find(root, index, NULL, NULL);
    if (!e) return NULL;
    void *item = e->item;
    rb_erase(&e->rb, &root->lkc_map);
    kfree(e);
    return item;
}

static void **radix_iter_at(struct radix_tree_iter *iter, struct rb_node *n)
{
    if (!n) return NULL;
    struct lkc_radix_node *e = rb_entry(n, struct lkc_radix_node, rb);
    iter->index = e->index;
    return &e->item;
}

void **lkc_radix_iter_first(const struct radix_tree_root *root, struct radix_tree_iter *iter, unsigned long start)
{
    // the first node whose index >= start
    struct rb_node *n = root->lkc_map.rb_node, *best = NULL;
    iter->lkc_root = root;
    while (n) {
        struct lkc_radix_node *e = rb_entry(n, struct lkc_radix_node, rb);
        if (e->index >= start) { best = n; n = n->rb_left; }
        else n = n->rb_right;
    }
    return radix_iter_at(iter, best);
}

// The next item is looked up again by index, so the walk may delete the item it stands on (uvm_test_file.c does).
void **lkc_radix_iter_next(struct radix_tree_iter *iter)
{
    if (iter->index == ULONG_MAX) return NULL;
    return lkc_radix_iter_first(iter->lkc_root, iter, iter->index + 1);
}
