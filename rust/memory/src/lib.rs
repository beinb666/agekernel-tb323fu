#![no_std]

use core::ffi::c_void;
use core::mem::size_of;
use core::ptr;
use core::sync::atomic::{AtomicU64, AtomicU8, Ordering};

type AgeStatus = i32;

const AGE_OK: AgeStatus = 0;
const AGE_EINVAL: AgeStatus = -1;
const AGE_ETIMEOUT: AgeStatus = -12;
const AGE_ECORRUPT: AgeStatus = -15;

const ARENA_BLOCK_MAGIC: u32 = 0x4245_4741;
const ARENA_ALLOCATION_MAGIC: u32 = 0x4145_4741;
const ARENA_ALLOCATION_FREED: u32 = 0x4645_4741;
const ARENA_GRANULE: usize = 16;
const ARENA_CANARY: u64 = 0x9e37_79b9_7f4a_7c15;
const LOCK_SPIN_LIMIT: u32 = 1_000_000;
const PAGE_SIZE: usize = 4096;
const PAGE_POOL_MAX_PAGES: usize = 8192;
const PAGE_POOL_BITMAP_SIZE: usize = PAGE_POOL_MAX_PAGES / 8;

#[repr(C)]
struct AgeArenaBlock {
    magic: u32,
    free: u32,
    size: usize,
    previous: *mut AgeArenaBlock,
    next: *mut AgeArenaBlock,
}

#[repr(C)]
struct AgeArenaAllocation {
    magic: u32,
    state: u32,
    block: *mut AgeArenaBlock,
    requested_size: usize,
    canary: u64,
}

#[repr(C)]
pub struct AgeArena {
    base: usize,
    size: usize,
    allocated: usize,
    peak_allocated: usize,
    head: *mut AgeArenaBlock,
    lock: u8,
    allocation_failures: u64,
    invalid_frees: u64,
    corruption_events: u64,
    lock_timeouts: u64,
}

#[repr(C)]
pub struct AgeArenaStats {
    size: usize,
    allocated: usize,
    peak_allocated: usize,
    available: usize,
    allocation_failures: u64,
    invalid_frees: u64,
    corruption_events: u64,
    lock_timeouts: u64,
}

#[repr(C)]
pub struct AgePagePool {
    base: usize,
    size: usize,
    page_count: u32,
    allocated_pages: u32,
    lock: u8,
    allocation_failures: u64,
    invalid_frees: u64,
    corruption_events: u64,
    lock_timeouts: u64,
    bitmap: [u8; PAGE_POOL_BITMAP_SIZE],
}

#[repr(C)]
pub struct AgePagePoolStats {
    size: usize,
    allocated: usize,
    available: usize,
    allocation_failures: u64,
    invalid_frees: u64,
    corruption_events: u64,
    lock_timeouts: u64,
}

const _: [(); 32] = [(); size_of::<AgeArenaBlock>()];
const _: [(); 32] = [(); size_of::<AgeArenaAllocation>()];
const _: [(); 80] = [(); size_of::<AgeArena>()];
const _: [(); 64] = [(); size_of::<AgeArenaStats>()];
const _: [(); 1088] = [(); size_of::<AgePagePool>()];
const _: [(); 56] = [(); size_of::<AgePagePoolStats>()];

fn power_of_two(value: usize) -> bool {
    value != 0 && value.is_power_of_two()
}

fn align_up(value: usize, alignment: usize) -> Option<usize> {
    if !power_of_two(alignment) {
        return None;
    }
    value
        .checked_add(alignment - 1)
        .map(|v| v & !(alignment - 1))
}

unsafe fn atomic_u64(address: *mut u64) -> &'static AtomicU64 {
    unsafe { &*address.cast::<AtomicU64>() }
}

unsafe fn counter_increment(address: *mut u64) {
    unsafe { atomic_u64(address) }.fetch_add(1, Ordering::Relaxed);
}

unsafe fn counter_load(address: *const u64) -> u64 {
    unsafe { atomic_u64(address.cast_mut()) }.load(Ordering::Relaxed)
}

unsafe fn bounded_lock(lock: *mut u8) -> bool {
    let atomic = unsafe { &*lock.cast::<AtomicU8>() };
    for _ in 0..LOCK_SPIN_LIMIT {
        if atomic
            .compare_exchange(0, 1, Ordering::Acquire, Ordering::Relaxed)
            .is_ok()
        {
            return true;
        }
        core::hint::spin_loop();
    }
    false
}

unsafe fn unlock(lock: *mut u8) {
    unsafe { &*lock.cast::<AtomicU8>() }.store(0, Ordering::Release);
}

unsafe fn arena_lock(arena: *mut AgeArena) -> bool {
    if unsafe { bounded_lock(ptr::addr_of_mut!((*arena).lock)) } {
        return true;
    }
    unsafe { counter_increment(ptr::addr_of_mut!((*arena).lock_timeouts)) };
    false
}

unsafe fn arena_unlock(arena: *mut AgeArena) {
    unsafe { unlock(ptr::addr_of_mut!((*arena).lock)) };
}

unsafe fn arena_range(arena: *const AgeArena, address: usize, size: usize) -> bool {
    let base = unsafe { (*arena).base };
    let arena_size = unsafe { (*arena).size };
    let Some(end) = base.checked_add(arena_size) else {
        return false;
    };
    address >= base && size <= arena_size && address <= end - size
}

fn arena_block_available(block_size: usize) -> usize {
    let overhead =
        size_of::<AgeArenaBlock>() + size_of::<AgeArenaAllocation>() + size_of::<u64>();
    block_size.saturating_sub(overhead)
}

unsafe fn arena_validate_locked(arena: *mut AgeArena) -> Option<usize> {
    let base = unsafe { (*arena).base };
    let size = unsafe { (*arena).size };
    let end = base.checked_add(size)?;
    let mut block = unsafe { (*arena).head };
    if block.is_null() {
        return None;
    }
    let mut previous = ptr::null_mut();
    let mut cursor = base;
    let maximum_blocks = size / size_of::<AgeArenaBlock>() + 1;
    let mut visited = 0usize;
    let mut available = 0usize;
    let mut allocated = 0usize;

    while !block.is_null() {
        visited = visited.checked_add(1)?;
        if visited > maximum_blocks
            || block as usize != cursor
            || !unsafe { arena_range(arena, block as usize, size_of::<AgeArenaBlock>()) }
        {
            return None;
        }
        let current = unsafe { &*block };
        if current.magic != ARENA_BLOCK_MAGIC
            || current.previous != previous
            || current.free > 1
            || current.size < size_of::<AgeArenaBlock>()
            || current.size & (ARENA_GRANULE - 1) != 0
            || current.size > end.checked_sub(cursor)?
        {
            return None;
        }
        let block_end = cursor.checked_add(current.size)?;
        if !current.next.is_null() && current.next as usize != block_end {
            return None;
        }
        if current.free != 0 {
            available = available.checked_add(arena_block_available(current.size))?;
        } else {
            allocated = allocated.checked_add(current.size)?;
        }
        previous = block;
        cursor = block_end;
        block = current.next;
    }
    if cursor != end || allocated != unsafe { (*arena).allocated } {
        return None;
    }
    Some(available)
}

unsafe fn arena_split(block: *mut AgeArenaBlock, consumed: usize) {
    let block_size = unsafe { (*block).size };
    let remaining = block_size - consumed;
    let minimum = size_of::<AgeArenaBlock>()
        + size_of::<AgeArenaAllocation>()
        + size_of::<u64>()
        + ARENA_GRANULE;
    if remaining < minimum {
        return;
    }
    let tail = unsafe { (block.cast::<u8>()).add(consumed).cast::<AgeArenaBlock>() };
    let next = unsafe { (*block).next };
    unsafe {
        ptr::write(
            tail,
            AgeArenaBlock {
                magic: ARENA_BLOCK_MAGIC,
                free: 1,
                size: remaining,
                previous: block,
                next,
            },
        );
        if !next.is_null() {
            (*next).previous = tail;
        }
        (*block).next = tail;
        (*block).size = consumed;
    }
}

fn arena_canary(block: *mut AgeArenaBlock, payload: usize, requested_size: usize) -> u64 {
    ARENA_CANARY ^ block as usize as u64 ^ payload as u64 ^ requested_size as u64
}

unsafe fn arena_merge_next(block: *mut AgeArenaBlock) {
    let next = unsafe { (*block).next };
    if next.is_null()
        || unsafe { (*next).free == 0 }
        || unsafe { (*next).magic != ARENA_BLOCK_MAGIC }
    {
        return;
    }
    unsafe {
        (*block).size += (*next).size;
        (*block).next = (*next).next;
        if !(*block).next.is_null() {
            (*(*block).next).previous = block;
        }
        (*next).magic = 0;
    }
}

/// Initializes a variable-size arena over caller-owned memory.
///
/// # Safety
/// `arena` must be writable and `base..base + size` must be a valid writable
/// region that remains exclusively owned by the arena until it is discarded.
#[no_mangle]
pub unsafe extern "C" fn age_arena_init(
    arena: *mut AgeArena,
    base: *mut c_void,
    size: usize,
) -> AgeStatus {
    if arena.is_null() || base.is_null() || size <= size_of::<AgeArenaBlock>() {
        return AGE_EINVAL;
    }
    let raw_base = base as usize;
    let Some(aligned_base) = align_up(raw_base, ARENA_GRANULE) else {
        return AGE_EINVAL;
    };
    let Some(raw_end) = raw_base.checked_add(size) else {
        return AGE_EINVAL;
    };
    let end = raw_end & !(ARENA_GRANULE - 1);
    if end <= aligned_base.saturating_add(size_of::<AgeArenaBlock>()) {
        return AGE_EINVAL;
    }
    let arena_size = end - aligned_base;
    let block = aligned_base as *mut AgeArenaBlock;
    unsafe {
        ptr::write_bytes(arena, 0, 1);
        (*arena).base = aligned_base;
        (*arena).size = arena_size;
        (*arena).head = block;
        ptr::write(
            block,
            AgeArenaBlock {
                magic: ARENA_BLOCK_MAGIC,
                free: 1,
                size: arena_size,
                previous: ptr::null_mut(),
                next: ptr::null_mut(),
            },
        );
    }
    AGE_OK
}

/// Allocates zeroed memory from an arena.
///
/// # Safety
/// `arena` must have been initialized by `age_arena_init` and must not be
/// concurrently modified except through this ABI.
#[no_mangle]
pub unsafe extern "C" fn age_arena_alloc(
    arena: *mut AgeArena,
    size: usize,
    mut alignment: usize,
) -> *mut c_void {
    if arena.is_null() || size == 0 || !power_of_two(alignment) {
        return ptr::null_mut();
    }
    alignment = alignment.max(ARENA_GRANULE);
    if !unsafe { arena_lock(arena) } {
        unsafe { counter_increment(ptr::addr_of_mut!((*arena).allocation_failures)) };
        return ptr::null_mut();
    }
    if unsafe { arena_validate_locked(arena) }.is_none() {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*arena).corruption_events));
            counter_increment(ptr::addr_of_mut!((*arena).allocation_failures));
            arena_unlock(arena);
        }
        return ptr::null_mut();
    }

    let mut block = unsafe { (*arena).head };
    while !block.is_null() {
        if unsafe { (*block).magic == ARENA_BLOCK_MAGIC && (*block).free != 0 } {
            let header_end = (block as usize)
                .checked_add(size_of::<AgeArenaBlock>())
                .and_then(|v| v.checked_add(size_of::<AgeArenaAllocation>()));
            let payload = header_end.and_then(|v| align_up(v, alignment));
            if let Some(payload) = payload {
                let end = payload
                    .checked_add(size)
                    .and_then(|v| v.checked_add(size_of::<u64>()));
                let consumed_end = end.and_then(|v| align_up(v, ARENA_GRANULE));
                let block_end = (block as usize).checked_add(unsafe { (*block).size });
                if let (Some(end), Some(consumed_end), Some(block_end)) =
                    (end, consumed_end, block_end)
                {
                    if end <= block_end && consumed_end <= block_end {
                        let consumed = consumed_end - block as usize;
                        unsafe { arena_split(block, consumed) };
                        unsafe { (*block).free = 0 };
                        let allocation = (payload - size_of::<AgeArenaAllocation>())
                            as *mut AgeArenaAllocation;
                        let canary = arena_canary(block, payload, size);
                        unsafe {
                            ptr::write(
                                allocation,
                                AgeArenaAllocation {
                                    magic: ARENA_ALLOCATION_MAGIC,
                                    state: 1,
                                    block,
                                    requested_size: size,
                                    canary,
                                },
                            );
                            ptr::write_unaligned((payload + size) as *mut u64, canary);
                            (*arena).allocated += (*block).size;
                            (*arena).peak_allocated =
                                (*arena).peak_allocated.max((*arena).allocated);
                            ptr::write_bytes(payload as *mut u8, 0, size);
                            arena_unlock(arena);
                        }
                        return payload as *mut c_void;
                    }
                }
            }
        }
        block = unsafe { (*block).next };
    }
    unsafe {
        arena_unlock(arena);
        counter_increment(ptr::addr_of_mut!((*arena).allocation_failures));
    }
    ptr::null_mut()
}

/// Releases an allocation previously returned by `age_arena_alloc`.
///
/// # Safety
/// `arena` must be initialized and `address` must be null or an outstanding
/// allocation from that arena.
#[no_mangle]
pub unsafe extern "C" fn age_arena_free(
    arena: *mut AgeArena,
    address: *mut c_void,
) -> AgeStatus {
    if arena.is_null() {
        return AGE_EINVAL;
    }
    if address.is_null() {
        return AGE_OK;
    }
    let payload = address as usize;
    let allocation_size = size_of::<AgeArenaAllocation>();
    if !unsafe { age_arena_owns(arena, address) }
        || payload < unsafe { (*arena).base }.saturating_add(allocation_size)
        || !unsafe { arena_range(arena, payload - allocation_size, allocation_size) }
    {
        unsafe { counter_increment(ptr::addr_of_mut!((*arena).invalid_frees)) };
        return AGE_EINVAL;
    }
    let allocation = (payload - allocation_size) as *mut AgeArenaAllocation;
    if !unsafe { arena_lock(arena) } {
        return AGE_ETIMEOUT;
    }
    if unsafe { arena_validate_locked(arena) }.is_none() {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*arena).corruption_events));
            arena_unlock(arena);
        }
        return AGE_ECORRUPT;
    }
    let block = unsafe { (*allocation).block };
    let requested = unsafe { (*allocation).requested_size };
    let block_valid = !block.is_null()
        && unsafe { arena_range(arena, block as usize, size_of::<AgeArenaBlock>()) };
    let bounds_valid = if block_valid {
        let minimum_payload = (block as usize)
            .checked_add(size_of::<AgeArenaBlock>())
            .and_then(|v| v.checked_add(allocation_size));
        let allocation_end = payload
            .checked_add(requested)
            .and_then(|v| v.checked_add(size_of::<u64>()));
        let block_end = (block as usize).checked_add(unsafe { (*block).size });
        minimum_payload.is_some_and(|minimum| payload >= minimum)
            && allocation_end
                .zip(block_end)
                .is_some_and(|(allocation_end, block_end)| allocation_end <= block_end)
    } else {
        false
    };
    if unsafe { (*allocation).magic != ARENA_ALLOCATION_MAGIC }
        || unsafe { (*allocation).state != 1 }
        || !block_valid
        || unsafe { (*block).magic != ARENA_BLOCK_MAGIC || (*block).free != 0 }
        || requested > unsafe { (*arena).size }
        || !bounds_valid
    {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*arena).invalid_frees));
            arena_unlock(arena);
        }
        return AGE_EINVAL;
    }
    let expected = arena_canary(block, payload, requested);
    let tail = unsafe { ptr::read_unaligned((payload + requested) as *const u64) };
    if unsafe { (*allocation).canary } != expected || tail != expected {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*arena).corruption_events));
            arena_unlock(arena);
        }
        return AGE_ECORRUPT;
    }
    unsafe {
        ptr::write_bytes(address.cast::<u8>(), 0, requested);
        (*allocation).magic = ARENA_ALLOCATION_FREED;
        (*allocation).state = 0;
        (*allocation).canary = 0;
        (*block).free = 1;
        (*arena).allocated = (*arena).allocated.saturating_sub((*block).size);
        arena_merge_next(block);
        let mut merged = block;
        if !(*block).previous.is_null() && (*(*block).previous).free != 0 {
            merged = (*block).previous;
            arena_merge_next(merged);
        }
        let _ = merged;
        arena_unlock(arena);
    }
    AGE_OK
}

/// Reports whether an address lies within an arena's backing region.
///
/// # Safety
/// `arena` must be null or point to a valid initialized `AgeArena`.
#[no_mangle]
pub unsafe extern "C" fn age_arena_owns(
    arena: *const AgeArena,
    address: *const c_void,
) -> bool {
    if arena.is_null() || address.is_null() {
        return false;
    }
    let base = unsafe { (*arena).base };
    let Some(end) = base.checked_add(unsafe { (*arena).size }) else {
        return false;
    };
    let value = address as usize;
    value >= base && value < end
}

/// Returns the usable free bytes in an arena.
///
/// # Safety
/// `arena` must be null or point to an initialized `AgeArena`.
#[no_mangle]
pub unsafe extern "C" fn age_arena_available(arena: *mut AgeArena) -> usize {
    if arena.is_null() || !unsafe { arena_lock(arena) } {
        return 0;
    }
    let available = unsafe { arena_validate_locked(arena) };
    if available.is_none() {
        unsafe { counter_increment(ptr::addr_of_mut!((*arena).corruption_events)) };
    }
    unsafe { arena_unlock(arena) };
    available.unwrap_or(0)
}

/// Validates all arena metadata and allocation accounting.
///
/// # Safety
/// `arena` must be null or point to an initialized `AgeArena`.
#[no_mangle]
pub unsafe extern "C" fn age_arena_validate(arena: *mut AgeArena) -> AgeStatus {
    if arena.is_null() {
        return AGE_EINVAL;
    }
    if !unsafe { arena_lock(arena) } {
        return AGE_ETIMEOUT;
    }
    let valid = unsafe { arena_validate_locked(arena) }.is_some();
    if !valid {
        unsafe { counter_increment(ptr::addr_of_mut!((*arena).corruption_events)) };
    }
    unsafe { arena_unlock(arena) };
    if valid {
        AGE_OK
    } else {
        AGE_ECORRUPT
    }
}

/// Copies consistent arena statistics to the caller.
///
/// # Safety
/// `arena` must be initialized and `stats` must be writable when non-null.
#[no_mangle]
pub unsafe extern "C" fn age_arena_get_stats(
    arena: *mut AgeArena,
    stats: *mut AgeArenaStats,
) -> AgeStatus {
    if arena.is_null() || stats.is_null() {
        return AGE_EINVAL;
    }
    if !unsafe { arena_lock(arena) } {
        return AGE_ETIMEOUT;
    }
    let Some(available) = (unsafe { arena_validate_locked(arena) }) else {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*arena).corruption_events));
            arena_unlock(arena);
        }
        return AGE_ECORRUPT;
    };
    unsafe {
        ptr::write(
            stats,
            AgeArenaStats {
                size: (*arena).size,
                allocated: (*arena).allocated,
                peak_allocated: (*arena).peak_allocated,
                available,
                allocation_failures: counter_load(ptr::addr_of!((*arena).allocation_failures)),
                invalid_frees: counter_load(ptr::addr_of!((*arena).invalid_frees)),
                corruption_events: counter_load(ptr::addr_of!((*arena).corruption_events)),
                lock_timeouts: counter_load(ptr::addr_of!((*arena).lock_timeouts)),
            },
        );
        arena_unlock(arena);
    }
    AGE_OK
}

unsafe fn page_pool_lock(pool: *mut AgePagePool) -> bool {
    if unsafe { bounded_lock(ptr::addr_of_mut!((*pool).lock)) } {
        return true;
    }
    unsafe { counter_increment(ptr::addr_of_mut!((*pool).lock_timeouts)) };
    false
}

unsafe fn page_pool_unlock(pool: *mut AgePagePool) {
    unsafe { unlock(ptr::addr_of_mut!((*pool).lock)) };
}

unsafe fn page_used(pool: *const AgePagePool, page: usize) -> bool {
    let byte = unsafe { (*pool).bitmap[page / 8] };
    byte & (1u8 << (page % 8)) != 0
}

unsafe fn page_mark(pool: *mut AgePagePool, page: usize, used: bool) {
    let byte = unsafe { &mut (*pool).bitmap[page / 8] };
    let mask = 1u8 << (page % 8);
    if used {
        *byte |= mask;
    } else {
        *byte &= !mask;
    }
}

unsafe fn page_pool_validate_locked(pool: *const AgePagePool) -> bool {
    let page_count = unsafe { (*pool).page_count as usize };
    if unsafe { (*pool).base == 0 || (*pool).size == 0 }
        || page_count == 0
        || page_count > PAGE_POOL_MAX_PAGES
        || unsafe { (*pool).size != page_count * PAGE_SIZE }
    {
        return false;
    }
    let allocated = (0..page_count)
        .filter(|&page| unsafe { page_used(pool, page) })
        .count();
    allocated == unsafe { (*pool).allocated_pages as usize }
}

/// Initializes a contiguous fixed-page allocator.
///
/// # Safety
/// `pool` must be writable and the page-aligned backing region must remain
/// valid and exclusively managed by the pool.
#[no_mangle]
pub unsafe extern "C" fn age_page_pool_init(
    pool: *mut AgePagePool,
    base: *mut c_void,
    size: usize,
) -> AgeStatus {
    let address = base as usize;
    if pool.is_null()
        || base.is_null()
        || address & (PAGE_SIZE - 1) != 0
        || size & (PAGE_SIZE - 1) != 0
        || address.checked_add(size).is_none()
    {
        return AGE_EINVAL;
    }
    let page_count = size / PAGE_SIZE;
    if page_count == 0 || page_count > PAGE_POOL_MAX_PAGES {
        return AGE_EINVAL;
    }
    unsafe {
        ptr::write_bytes(pool, 0, 1);
        (*pool).base = address;
        (*pool).size = size;
        (*pool).page_count = page_count as u32;
    }
    AGE_OK
}

/// Allocates a zeroed contiguous page run.
///
/// # Safety
/// `pool` must have been initialized and must only be modified through this ABI.
#[no_mangle]
pub unsafe extern "C" fn age_page_pool_alloc(
    pool: *mut AgePagePool,
    size: usize,
) -> *mut c_void {
    if pool.is_null()
        || size == 0
        || size > unsafe { (*pool).size }
        || size.checked_add(PAGE_SIZE - 1).is_none()
    {
        return ptr::null_mut();
    }
    let needed = size.div_ceil(PAGE_SIZE);
    let page_count = unsafe { (*pool).page_count as usize };
    if needed == 0 || needed > page_count {
        return ptr::null_mut();
    }
    if !unsafe { page_pool_lock(pool) } {
        unsafe { counter_increment(ptr::addr_of_mut!((*pool).allocation_failures)) };
        return ptr::null_mut();
    }
    if !unsafe { page_pool_validate_locked(pool) } {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*pool).corruption_events));
            counter_increment(ptr::addr_of_mut!((*pool).allocation_failures));
            page_pool_unlock(pool);
        }
        return ptr::null_mut();
    }
    for start in 0..=page_count - needed {
        if (0..needed).any(|page| unsafe { page_used(pool, start + page) }) {
            continue;
        }
        for page in 0..needed {
            unsafe { page_mark(pool, start + page, true) };
        }
        unsafe {
            (*pool).allocated_pages += needed as u32;
            page_pool_unlock(pool);
        }
        let address = unsafe { (*pool).base + start * PAGE_SIZE };
        unsafe { ptr::write_bytes(address as *mut u8, 0, needed * PAGE_SIZE) };
        return address as *mut c_void;
    }
    unsafe {
        page_pool_unlock(pool);
        counter_increment(ptr::addr_of_mut!((*pool).allocation_failures));
    }
    ptr::null_mut()
}

/// Releases a contiguous page run.
///
/// # Safety
/// `address` and `size` must identify a live allocation from `pool`, or both
/// may be zero/null.
#[no_mangle]
pub unsafe extern "C" fn age_page_pool_free(
    pool: *mut AgePagePool,
    address: *mut c_void,
    size: usize,
) -> AgeStatus {
    if pool.is_null() {
        return AGE_EINVAL;
    }
    if address.is_null() && size == 0 {
        return AGE_OK;
    }
    let value = address as usize;
    let base = unsafe { (*pool).base };
    let pool_size = unsafe { (*pool).size };
    let valid = !address.is_null()
        && size != 0
        && size <= pool_size
        && value >= base
        && base.checked_add(pool_size).is_some_and(|end| value < end)
        && value & (PAGE_SIZE - 1) == 0
        && size.checked_add(PAGE_SIZE - 1).is_some();
    if !valid {
        unsafe { counter_increment(ptr::addr_of_mut!((*pool).invalid_frees)) };
        return AGE_EINVAL;
    }
    let count = size.div_ceil(PAGE_SIZE);
    let start = (value - base) / PAGE_SIZE;
    let page_count = unsafe { (*pool).page_count as usize };
    if count == 0 || count > page_count || start > page_count - count {
        unsafe { counter_increment(ptr::addr_of_mut!((*pool).invalid_frees)) };
        return AGE_EINVAL;
    }
    if !unsafe { page_pool_lock(pool) } {
        return AGE_ETIMEOUT;
    }
    if !unsafe { page_pool_validate_locked(pool) } {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*pool).corruption_events));
            page_pool_unlock(pool);
        }
        return AGE_ECORRUPT;
    }
    if (0..count).any(|page| !unsafe { page_used(pool, start + page) }) {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*pool).invalid_frees));
            page_pool_unlock(pool);
        }
        return AGE_EINVAL;
    }
    unsafe { ptr::write_bytes(address.cast::<u8>(), 0, count * PAGE_SIZE) };
    for page in 0..count {
        unsafe { page_mark(pool, start + page, false) };
    }
    unsafe {
        (*pool).allocated_pages = (*pool).allocated_pages.saturating_sub(count as u32);
        page_pool_unlock(pool);
    }
    AGE_OK
}

/// Reports whether an address lies within a pool's backing region.
///
/// # Safety
/// `pool` must be null or point to a valid initialized `AgePagePool`.
#[no_mangle]
pub unsafe extern "C" fn age_page_pool_owns(
    pool: *const AgePagePool,
    address: *const c_void,
) -> bool {
    if pool.is_null() || address.is_null() {
        return false;
    }
    let base = unsafe { (*pool).base };
    let Some(end) = base.checked_add(unsafe { (*pool).size }) else {
        return false;
    };
    let value = address as usize;
    value >= base && value < end
}

/// Returns the free capacity in a page pool.
///
/// # Safety
/// `pool` must be null or point to an initialized `AgePagePool`.
#[no_mangle]
pub unsafe extern "C" fn age_page_pool_available(pool: *mut AgePagePool) -> usize {
    if pool.is_null() || !unsafe { page_pool_lock(pool) } {
        return 0;
    }
    if !unsafe { page_pool_validate_locked(pool) } {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*pool).corruption_events));
            page_pool_unlock(pool);
        }
        return 0;
    }
    let available = (unsafe { (*pool).page_count - (*pool).allocated_pages }) as usize * PAGE_SIZE;
    unsafe { page_pool_unlock(pool) };
    available
}

/// Copies consistent page-pool statistics to the caller.
///
/// # Safety
/// `pool` must be initialized and `stats` must be writable when non-null.
#[no_mangle]
pub unsafe extern "C" fn age_page_pool_get_stats(
    pool: *mut AgePagePool,
    stats: *mut AgePagePoolStats,
) -> AgeStatus {
    if pool.is_null() || stats.is_null() {
        return AGE_EINVAL;
    }
    if !unsafe { page_pool_lock(pool) } {
        return AGE_ETIMEOUT;
    }
    if !unsafe { page_pool_validate_locked(pool) } {
        unsafe {
            counter_increment(ptr::addr_of_mut!((*pool).corruption_events));
            page_pool_unlock(pool);
        }
        return AGE_ECORRUPT;
    }
    let allocated = unsafe { (*pool).allocated_pages as usize } * PAGE_SIZE;
    unsafe {
        ptr::write(
            stats,
            AgePagePoolStats {
                size: (*pool).size,
                allocated,
                available: (*pool).size - allocated,
                allocation_failures: counter_load(ptr::addr_of!((*pool).allocation_failures)),
                invalid_frees: counter_load(ptr::addr_of!((*pool).invalid_frees)),
                corruption_events: counter_load(ptr::addr_of!((*pool).corruption_events)),
                lock_timeouts: counter_load(ptr::addr_of!((*pool).lock_timeouts)),
            },
        );
        page_pool_unlock(pool);
    }
    AGE_OK
}

#[cfg(not(test))]
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo<'_>) -> ! {
    loop {
        core::hint::spin_loop();
    }
}

#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_eh_personality() {}
