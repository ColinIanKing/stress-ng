/*
 * Copyright (C) 2017-2021 Canonical, Ltd.
 * Copyright (C) 2022-2026 Colin Ian King.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 *
 */
#include "stress-ng.h"
#include "core-builtin.h"
#include "core-cpu-cache.h"
#include "core-mmap.h"
#include "core-put.h"

#if defined(HAVE_SYS_SHM_H)
#include <sys/shm.h>
#endif

#if defined(HAVE_ASM_X86_REP_STOSQ) &&  \
    !defined(__ILP32__)
#define USE_ASM_X86_REP_STOSQ
#endif

/*
 *  stress_mmap_set()
 *	set mmap'd data, touching pages in
 *	a specific pattern - check with
 *	stress_mmap_check().
 */
void OPTIMIZE3 HOT stress_mmap_set(
	uint8_t *buf,
	const size_t sz,
	const size_t page_size)
{
	register uint64_t val = stress_mwc64();
	register uint64_t *ptr = (uint64_t *)shim_assume_aligned(buf, 8);
	register const uint64_t *end = (uint64_t *)shim_assume_aligned((buf + sz), 8);
#if defined(USE_ASM_X86_REP_STOSQ)
        register const uint32_t loops = (uint32_t)(page_size >> 3);
#endif

	while (ptr < end) {
#if !defined(USE_ASM_X86_REP_STOSQ)
		register const uint64_t *page_end = (uint64_t *)((uintptr_t)ptr + page_size);
#endif

		if (UNLIKELY(!stress_continue_flag()))
			break;

		/*
		 *  ..and fill a page with uint64_t values
		 */
#if defined(USE_ASM_X86_REP_STOSQ)
        __asm__ __volatile__(
                "mov %0,%%rax\n;"
                "mov %1,%%rdi\n;"
                "mov %2,%%ecx\n;"
                "rep stosq %%rax,%%es:(%%rdi);\n"
                :
                : "r" (val),
		  "r" (ptr),
                  "r" (loops)
                : "ecx","rdi","rax");
		ptr += loops;
#else
		page_end = STRESS_MINIMUM(end, page_end);

		while (ptr < page_end) {
			ptr[0x00] = val;
			ptr[0x01] = val;
			ptr[0x02] = val;
			ptr[0x03] = val;
			ptr[0x04] = val;
			ptr[0x05] = val;
			ptr[0x06] = val;
			ptr[0x07] = val;
			ptr[0x08] = val;
			ptr[0x09] = val;
			ptr[0x0a] = val;
			ptr[0x0b] = val;
			ptr[0x0c] = val;
			ptr[0x0d] = val;
			ptr[0x0e] = val;
			ptr[0x0f] = val;
			ptr += 16;
		}
#endif
		val++;
	}
}

/*
 *  stress_mmap_check()
 *	check if mmap'd data is sane
 */
int OPTIMIZE3 HOT stress_mmap_check(
	uint8_t *buf,
	const size_t sz,
	const size_t page_size)
{
	register uint64_t *ptr = (uint64_t *)shim_assume_aligned(buf, 8);
	register const uint64_t *end = (uint64_t *)shim_assume_aligned((buf + sz), 8);

	while (LIKELY((ptr < end) && stress_continue_flag())) {
		register const uint64_t *page_end = (uint64_t *)((uintptr_t)ptr + page_size);

		while (ptr < page_end) {
			register uint64_t sum;

			sum  = ptr[0x00];
			sum ^= ptr[0x01];
			sum ^= ptr[0x02];
			sum ^= ptr[0x03];
			sum ^= ptr[0x04];
			sum ^= ptr[0x05];
			sum ^= ptr[0x06];
			sum ^= ptr[0x07];
			sum ^= ptr[0x08];
			sum ^= ptr[0x09];
			sum ^= ptr[0x0a];
			sum ^= ptr[0x0b];
			sum ^= ptr[0x0c];
			sum ^= ptr[0x0d];
			sum ^= ptr[0x0e];
			sum ^= ptr[0x0f];
			sum ^= ptr[0x10];
			sum ^= ptr[0x11];
			sum ^= ptr[0x12];
			sum ^= ptr[0x13];
			sum ^= ptr[0x14];
			sum ^= ptr[0x15];
			sum ^= ptr[0x16];
			sum ^= ptr[0x17];
			sum ^= ptr[0x18];
			sum ^= ptr[0x19];
			sum ^= ptr[0x1a];
			sum ^= ptr[0x1b];
			sum ^= ptr[0x1c];
			sum ^= ptr[0x1d];
			sum ^= ptr[0x1e];
			sum ^= ptr[0x1f];
			ptr += 32;
			if (UNLIKELY(sum))
				return -1;
		}
	}
	return 0;
}

/*
 *  stress_mmap_set_light()
 *	set mmap'd data, touching pages in
 *	a specific pattern at start of each page - check with
 *	stress_mmap_check_light().
 */
void OPTIMIZE3 HOT stress_mmap_set_light(
	uint8_t *buf,
	const size_t sz,
	const size_t page_size)
{
	register uint64_t *ptr = (uint64_t *)shim_assume_aligned(buf, 8);
	register uint64_t val = stress_mwc64();
	register const uint64_t *end = (uint64_t *)shim_assume_aligned((buf + sz), 8);
	register const size_t ptr_inc = page_size / sizeof(*ptr);

	while (LIKELY(ptr < end)) {
		*ptr = val;
		ptr += ptr_inc;
		val++;
	}
}

/*
 *  stress_mmap_check_light()
 *	check if mmap'd data is sane
 */
int OPTIMIZE3 HOT stress_mmap_check_light(
	uint8_t *buf,
	const size_t sz,
	const size_t page_size)
{
	register const uint64_t *ptr = (uint64_t *)shim_assume_aligned(buf, 8);
	register uint64_t val = *ptr;
	register const uint64_t *end = (uint64_t *)shim_assume_aligned((buf + sz), 8);
	register const size_t ptr_inc = page_size / sizeof(*ptr);

	while (LIKELY(ptr < end)) {
		if (UNLIKELY(*ptr != val))
			return -1;
		ptr += ptr_inc;
		val++;
	}
	return 0;
}

/*
 *  stress_mmap_populate()
 *	try mmap with MAP_POPULATE option, if it fails
 *	retry without MAP_POPULATE. This prefaults pages
 *	into memory to avoid faulting during stressor
 *	execution. Useful for mappings that get accessed
 *	immediately after being mmap'd.
 *
 *	Don't populate if MAP_POPULATE is not available
 *	and if fd is used to avoid potential SIGBUS faults
 *	if the file can't back the pages.
 */
void *stress_mmap_populate(
	void *addr,
	size_t length,
	int prot,
	int flags,
	int fd,
	off_t offset)
{
	void *ret;

#if defined(MAP_POPULATE)
	flags |= MAP_POPULATE;
	ret = mmap(addr, length, prot, flags, fd, offset);
	if (ret != MAP_FAILED)
		return ret;
	/* remove flag, try again */
	flags &= ~MAP_POPULATE;
#endif
	ret = mmap(addr, length, prot, flags, fd, offset);
	if (ret == MAP_FAILED)
		return ret;
	if (fd < 0)
		stress_mmap_populate_forward(ret, length, prot);
	return ret;
}

/*
 *  stress_mmap_anon_shared()
 *	simplified anonymous shared mmap, use SYSV shm for
 *	systems that don't support this feature
 */
void *stress_mmap_anon_shared(const size_t length, const int prot)
{
#if defined(HAVE_SYS_SHM_H) &&	\
    defined(__fiwix__)
	int shmid;
	void *addr;
	int shm_flag = IPC_CREAT | IPC_EXCL | S_IRUSR | S_IWUSR;
	const int prot_flag = prot & (PROT_READ | PROT_WRITE | PROT_EXEC);
	int saved_errno;

	shmid = shmget(IPC_PRIVATE, length, shm_flag);
	if (shmid < 0)
		return NULL;
        addr = shmat(shmid, NULL, 0);
        if (shmctl(shmid, IPC_RMID, NULL) < 0) {
		if (addr != (void *)-1)
			(void)shmdt(addr);
		return NULL;
	}
	if (addr == (void *)-1)
		return MAP_FAILED;

	saved_errno = errno;
	(void)mprotect(addr, length, prot_flag);
	errno = saved_errno;
	return addr;
#else
	const int prot_flag = prot & (PROT_READ | PROT_WRITE | PROT_EXEC);

	return mmap(NULL, length, prot_flag, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
#endif
}

/*
 *  MAP_HUGE_2MB and MAP_HUGE_1GB are defined in <linux/mman.h> which
 *  is not included here, so provide fallbacks from MAP_HUGE_SHIFT
 */
#if !defined(MAP_HUGE_2MB) && defined(MAP_HUGE_SHIFT)
#define MAP_HUGE_2MB	(21 << MAP_HUGE_SHIFT)
#endif
#if !defined(MAP_HUGE_1GB) && defined(MAP_HUGE_SHIFT)
#define MAP_HUGE_1GB	(30 << MAP_HUGE_SHIFT)
#endif

#if defined(MAP_HUGETLB) &&	\
    (defined(MAP_HUGE_2MB) ||	\
     defined(MAP_HUGE_1GB))
/*
 *  stress_mapping_hugetlb_size()
 *	check if a mapping starting at address addr is a 2MB or 1GB
 *	HUGETLB mapped region
 */
static size_t stress_mapping_hugetlb_size(void *addr)
{
#if defined(__linux__)
	FILE *fp;
	const pid_t pid = getpid();
	char path[PATH_MAX];
	char buf[4096];
	size_t hugetlb_size = 0;
	bool addr_match = false;
	uintptr_t addr_begin = 0;
	uintptr_t addr_end = 0;

	(void)snprintf(path, sizeof(path), "/proc/%" PRIdMAX "/smaps", (intmax_t)pid);
	fp = fopen(path, "r");
	if (!fp) {
		/* can't open, can't assume it's huge */
		return 0;
	}
	while (fgets(buf, sizeof(buf), fp) != NULL) {
		if (addr_match) {
			/* VmFlags has ht if is HUGETLB mapped region */
			if (!shim_strncmp(buf, "VmFlags:", 7) &&
			    shim_strstr(buf + 8, " ht")) {
				hugetlb_size = (size_t)(addr_end - addr_begin);
				break;
			}
		} else {
			/* Scan for a matching start address */
			if ((sscanf(buf, "%" SCNxPTR "-%" SCNxPTR "%*s", &addr_begin, &addr_end) == 2) &&
			    (addr_begin == (uintptr_t)addr) &&
			    (addr_begin < addr_end))
				addr_match = true;
		}
	}

	(void)fclose(fp);

	return hugetlb_size;
#else
	(void)addr;

	return 0;
#endif
}
#endif

/*
 *  stress_munmap_force()
 *	force retry munmap on ENOMEM or EINVAL errors as these can be due
 *	to low memory not allowing memory to be released
 *
 *	this is not a munmap shim, it's a forceful munmap to cope
 *	with unexpected low memory or hugetlb umapping errors
 */
int stress_munmap_force(void *addr, const size_t length)
{
	int ret;
	int i;
#if defined(MAP_HUGETLB) &&	\
    defined(MAP_HUGE_2MB)
	const uintptr_t size2MB = (1ULL << 21);
#endif
#if defined(MAP_HUGETLB) &&	\
    defined(MAP_HUGE_1GB)
	const uintptr_t size1GB = (1ULL << 30);
#endif
#if defined(MAP_HUGETLB) &&	\
    (defined(MAP_HUGE_1GB) ||	\
     defined(MAP_HUGE_2MB))
	const size_t page_size = stress_memory_page_size_get();
	const size_t max_size = SIZE_MAX - (page_size - 1);
#endif

	for (i = 1; i <= 10; i++) {
		int saved_errno;

		ret = munmap(addr, length);
		if (LIKELY(ret == 0))
			break;
		saved_errno = errno;
		/*
		 *  EINVAL on munmap can occur if a huge page has
		 *  been mapped with a size less than the huge page.
		 *  In these cases, check the alignment and if
		 *  huge page aligned then redo the munmap with the
		 *  huge page sizes to unmap them.
		 */
#if defined(MAP_HUGETLB)
		if (saved_errno == EINVAL) {
#if defined(MAP_HUGE_1GB) ||	\
    defined(MAP_HUGE_2MB)
			size_t hugetlb_size = stress_mapping_hugetlb_size(addr);
#endif

			/* Sanity check hugetlb_size */
			if (hugetlb_size < page_size)
				hugetlb_size = page_size;
			if (hugetlb_size > max_size)
				hugetlb_size = max_size;
#if defined(MAP_HUGE_1GB)
			if ((length < size1GB) &&
			    (((uintptr_t)addr & (size1GB - 1)) == 0) &&
			    ((hugetlb_size & (size1GB - 1)) == 0)) {
				ret = munmap(addr, hugetlb_size);
				if (ret == 0)
					break;
				saved_errno = errno;
			}
#endif
#if defined(MAP_HUGE_2MB)
			if ((length < size2MB) &&
			    (((uintptr_t)addr & (size2MB - 1)) == 0) &&
			    ((hugetlb_size & (size2MB - 1)) == 0)) {
				ret = munmap(addr, hugetlb_size);
				if (ret == 0)
					break;
				saved_errno = errno;
			}
#endif
		}
#endif
		if (saved_errno != ENOMEM)
			break;
		(void)shim_usleep(10000 * i);
		errno = saved_errno;
	}
	return ret;
}

/*
 *  stress_munmap_anon_shared()
 *	unmap for stress_mmap_anon_shared, use SYSV shm for
 *	systems that don't support this feature
 */
int stress_munmap_anon_shared(void *addr, const size_t length)
{
#if defined(HAVE_SYS_SHM_H) &&	\
    defined(__fiwix__)
	(void)length;

	return shmdt(addr);
#else
	return munmap(addr, length);
#endif
}

#define STRESS_PAGE_SOFT_DIRTY	(STRESS_BIT_ULL(55))
#define STRESS_PAGE_EXCLUSIVE	(STRESS_BIT_ULL(56))
#define STRESS_PAGE_SWAPPED	(STRESS_BIT_ULL(62))
#define STRESS_PAGE_PRESENT	(STRESS_BIT_ULL(63))
#define STRESS_PAGE_PFN_MASK	(STRESS_BIT_ULL(55) - 1)

#if defined(__linux__)
/*
 *  stress_mmap_pread()
 *	perform pread if available, otherwise seek + read,
 *	only required for stress_mmap_stats()
 */
static inline ssize_t stress_mmap_pread(
	const int fd,
	void *buf, size_t count,
	const off_t offset)
{
#if defined(HAVE_PREADV) && 0
	return pread(fd, buf, count, offset);
#else
	if (lseek(fd, offset, SEEK_SET) == (off_t)-1)
		return (ssize_t)-1;
	return read(fd, buf, count);
#endif
}
#endif

#define PHYS_ADDR_UNKNOWN	(~(uintptr_t)0)

/*
 *  stress_mmap_stats()
 *	attempt to read physical page statistics on all pages in a mapping
 */
int stress_mmap_stats(void *addr, const size_t length, stress_mmap_stats_t *stats)
{
#if defined(__linux__)
	int fd;
	const size_t page_size = stress_memory_page_size_get();
	uintptr_t virt_addr;
	uintptr_t prev_phys_addr = PHYS_ADDR_UNKNOWN;
	const uintptr_t virt_begin = (uintptr_t)addr;
	const uintptr_t virt_end = virt_begin + length;
	off_t offset = (off_t)(sizeof(uint64_t) * (virt_begin / page_size));

	if (!stats)
		return -1;

	(void)memset(stats, 0, sizeof(*stats));
	stats->pages_mapped = length / page_size;

	fd = open("/proc/self/pagemap", O_RDONLY);
	if (fd < 0)
		return -1;

	for (virt_addr = virt_begin; virt_addr < virt_end; virt_addr += page_size, offset += sizeof(uint64_t)) {
		uint64_t info = 0;

		if (stress_mmap_pread(fd, &info, sizeof(info), offset) != sizeof(info)) {
			stats->pages_unknown++;
		} else {
			if (info & STRESS_PAGE_SOFT_DIRTY)
				stats->pages_dirtied++;
			if (info & STRESS_PAGE_EXCLUSIVE)
				stats->pages_exclusive++;
			if (info & STRESS_PAGE_SWAPPED)
				stats->pages_swapped++;
			if (info & STRESS_PAGE_PRESENT) {
				const uintptr_t phys_addr = (info & STRESS_PAGE_PFN_MASK) * page_size;

				if (phys_addr == 0)
					stats->pages_null++;
				else if ((prev_phys_addr == PHYS_ADDR_UNKNOWN) && (phys_addr != 0)) {
					stats->pages_contiguous++;
					stats->pages_present++;
				} else if (phys_addr == prev_phys_addr + page_size) {
					stats->pages_contiguous++;
					stats->pages_present++;
				} else {
					stats->pages_present++;
				}
				prev_phys_addr = phys_addr;
			}
		}
	}
	(void)close(fd);

	return 0;
#else
	(void)addr;
	(void)length;

	if (stats)
		(void)memset(stats, 0, sizeof(*stats));

	return -1;
#endif
}

/*
 *  stress_mmap_stats_sum()
 *	sum stats into stats_total for running totals
 */
void stress_mmap_stats_sum(
	stress_mmap_stats_t *stats_total,
	const stress_mmap_stats_t *stats)
{
	stats_total->pages_mapped += stats->pages_mapped;
	stats_total->pages_present += stats->pages_present;
	stats_total->pages_swapped += stats->pages_swapped;
	stats_total->pages_dirtied += stats->pages_dirtied;
	stats_total->pages_exclusive += stats->pages_exclusive;
	stats_total->pages_unknown += stats->pages_unknown;
	stats_total->pages_null += stats->pages_null;
	stats_total->pages_contiguous += stats->pages_contiguous;
}

/*
 *  stress_mmap_stats_report()
 *	report mmap region stats
 */
void stress_mmap_stats_report(
	stress_args_t *args,
	const stress_mmap_stats_t *stats,
	const int flags)
{
	if (stats->pages_mapped > 0) {
		double pc;

		if (flags & STRESS_MMAP_REPORT_FLAGS_TOTAL)
			stress_metrics_set(args, "pages mmapped", (double)stats->pages_mapped, STRESS_METRIC_GEOMETRIC_MEAN);

		if (flags & STRESS_MMAP_REPORT_FLAGS_PRESENT) {
			pc = 100.0 * (double)stats->pages_present / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages present", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}

		if (flags & STRESS_MMAP_REPORT_FLAGS_SWAPPED) {
			pc = 100.0 * (double)stats->pages_swapped / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages swapped", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}

		if (flags & STRESS_MMAP_REPORT_FLAGS_DIRTIED) {
			pc = 100.0 * (double)stats->pages_dirtied / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages dirtied", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}

		if (flags & STRESS_MMAP_REPORT_FLAGS_EXCLUSIVE) {
			pc = 100.0 * (double)stats->pages_exclusive / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages exclusive", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}

		if (flags & STRESS_MMAP_REPORT_FLAGS_UKNOWN) {
			pc = 100.0 * (double)stats->pages_unknown / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages unknown", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}

		if (flags & STRESS_MMAP_REPORT_FLAGS_NULL) {
			pc = 100.0 * (double)stats->pages_null / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages null", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}

		if ((flags & STRESS_MMAP_REPORT_FLAGS_CONTIGUOUS) &&
		    (stats->pages_null == 0) && (stats->pages_present > 0)) {
			pc = 100.0 * (double)stats->pages_contiguous / (double)stats->pages_mapped;
			stress_metrics_set(args, "% pages physically contiguous", pc, STRESS_METRIC_GEOMETRIC_MEAN);
		}
	}
}

/*
 *  stress_mmap_populate_forward()
 *	populate pages in forward direction in a mmap'd region,
 *	if PROT_WRITE then read/write data,
 *	if PROT_READ, read data
 *	if no read/write protection, don't do anything
 */
void OPTIMIZE3 HOT stress_mmap_populate_forward(
	void *addr,
	const size_t len,
	const int prot)
{
	register const size_t page_size = stress_memory_page_size_get();
	register volatile uint8_t *ptr = (uint8_t *)addr;
	register const uint8_t *ptr_end = (uint8_t *)addr + len;

	if ((prot & (PROT_READ | PROT_WRITE)) == (PROT_READ | PROT_WRITE))  {
		while (LIKELY((ptr < ptr_end) && stress_continue_flag())) {
			register uint8_t val;

			val = *ptr;
			stress_asm_mb();
			*ptr = val + 1;
			stress_asm_mb();
			*ptr = val;
			ptr += page_size;
		}
	} else if (prot & PROT_READ) {
		while (LIKELY((ptr < ptr_end) && stress_continue_flag())) {
			(void)*ptr;
			stress_asm_mb();
			ptr += page_size;
		}
	}
}

/*
 *  stress_mmap_populate_reverse()
 *	populate pages in reverse direction in a mmap'd region,
 *	if PROT_WRITE then read/write data,
 *	if PROT_READ, read data
 *	if no read/write protection, don't do anything
 */
void OPTIMIZE3 HOT stress_mmap_populate_reverse(
	void *addr,
	const size_t len,
	const int prot)
{
	register const size_t page_size = stress_memory_page_size_get();
	register volatile uint8_t *ptr = (uint8_t *)(((uintptr_t)addr + len - 1) & ~(page_size - 1));
	register const uint8_t *ptr_start = (uint8_t *)addr;

	if ((prot & (PROT_READ | PROT_WRITE)) == (PROT_READ | PROT_WRITE))  {
		while ((ptr >= ptr_start) && stress_continue_flag()) {
			register uint8_t val;

			val = *ptr;
			stress_asm_mb();
			*ptr = val + 1;
			stress_asm_mb();
			*ptr = val;
			ptr -= page_size;
		}
	} else if (prot & PROT_READ) {
		while ((ptr >= ptr_start) && stress_continue_flag()) {

			(void)*ptr;
			stress_asm_mb();
			ptr -= page_size;
		}
	}
}

/*
 *  stress_mmap_discontiguous()
 *  	attempt to break up mapping into various page sized
 *	discontiguous physical pages
 */
void OPTIMIZE3 stress_mmap_discontiguous(void *addr, const size_t len)
{
#if defined(HAVE_MADVISE) &&	\
    defined(MADV_DONTNEED)
	size_t i;
	static const size_t page_sizes[] = {
		1 * 1024 * 1024 * 1024,
		16 * 1024 * 1024,
		2 * 1024 * 1024,
		256 * 1024,
		64 * 1024,
		8192,
		4096,
	};

	for (i = 0; (i < SIZEOF_ARRAY(page_sizes)) && stress_continue_flag(); i++) {
		const size_t page_size = page_sizes[i];
		register const size_t page_2_skip = page_size << 1;
		register uint8_t *ptr = (uint8_t *)addr;
		register const uint8_t *ptr_end = ptr + len;

		if (len < page_size)
			continue;
#if defined(MADV_NOHUGEPAGE)
		(void)madvise(addr, len, MADV_NOHUGEPAGE);
#endif
#if defined(MADV_UNMERGEABLE)
		(void)madvise(addr, len, MADV_UNMERGEABLE);
#endif
		if (madvise(addr, len, MADV_DONTNEED) < 0)
			return;

		while ((ptr < ptr_end) && stress_continue_flag()) {
			*(volatile uint8_t *)ptr;
			ptr += page_2_skip;
		}
	}
#else
	(void)addr;
	(void)len;
#endif
}


/*
 *  stress_mmap_get()
 *	get mmap mappings
 */
static int stress_mmap_get(
	const char *buffer,
	const size_t page_size,
	const int prot_mask,
	const bool alloc_addrs,
	const bool alloc_path,
	stress_mmap_t *mmap)
{
	char tmppath[1024];
	char perms[6];
	uint64_t offset;
	const uintmax_t max_addr = UINTMAX_MAX - (UINTMAX_MAX >> 1);
	uint64_t begin;
	uint64_t end;
	int64_t  n_pages;
	const size_t max_pages = 0x80000000UL / page_size;
	int prot;

	tmppath[0] = '\0';
	if (sscanf(buffer, "%" SCNx64 "-%" SCNx64
		   " %5s %" SCNx64 " %*x:%*x %*d %1023s",
		   &begin, &end, perms, &offset, tmppath) != 5) {
		return -1;
	}

	prot = ((perms[0] == 'r') ? STRESS_MMAP_READ : 0) |
	       ((perms[1] == 'w') ? STRESS_MMAP_WRITE : 0) |
	       ((perms[2] == 'x') ? STRESS_MMAP_EXEC : 0) |
	       ((perms[3] == 'p') ? STRESS_MMAP_PRIVATE : 0) |
	       ((perms[3] == 's') ? STRESS_MMAP_SHARED: 0) |
	       ((tmppath[0] == '\0') ? STRESS_MMAP_ANON : 0);

	if ((prot_mask != 0) && (prot & prot_mask) == 0)
		return -1;

	/* Avoid vdso and vvar */
	if (shim_strncmp("[v", tmppath, 2) == 0)
		return -1;

	/* Ignore bad ranges */
	if ((begin >= end) || (begin == 0) || (end == 0) || (end >= max_addr))
		return -1;

	n_pages = (int64_t)(end / page_size) - (int64_t)(begin / page_size);
	/* Extra paranoid */
	if (n_pages <= 0)
		return -1;
	mmap->n_pages = (size_t)n_pages;

	/* Skip invalid or huge ranges */
	if ((mmap->n_pages == 0) || (mmap->n_pages > max_pages))
		return -1;
	mmap->mmap_begin = (uintptr_t)begin;
	mmap->mmap_end = (uintptr_t)end;
	mmap->mmap_offset = (uintptr_t)offset;
	mmap->addrs = NULL;
	mmap->path = NULL;
	mmap->prot = prot;
	mmap->flags = 0;
	mmap->size = n_pages * page_size;

	if (alloc_addrs) {
		size_t i;
		uintptr_t addr = mmap->mmap_begin;

		mmap->addrs = (uintptr_t *)calloc(mmap->n_pages, sizeof(uintptr_t));
		if (!mmap->addrs)
			return -1;

		for (i = 0; i < mmap->n_pages; i++) {
			mmap->addrs[i] = addr;
			addr += page_size;
		}
	}
	if (alloc_path) {
		mmap->path = strdup(tmppath);
		if (!mmap->path) {
			if (mmap->addrs) {
				free(mmap->addrs);
				mmap->addrs = NULL;
			}
			return -1;
		}
	}

	return 0;
}

/*
 *  stress_mmaps_get()
 *  	get process space read-only mappings
 */
int stress_mmaps_get(
	const pid_t pid,		/* PID, -1 = oneself */
	const size_t page_size,		/* page size */
	const int prot_mask,		/* prot mask to match mappings */
	const bool alloc_addrs,		/* true = alloc page mappings */
	const bool alloc_paths,		/* true = alloc mapping path */
	stress_mmaps_t *mmaps)		/* mappings struct */
{
	FILE *fp;
	char buffer[1024];
	size_t n_mmaps;
	size_t i;

	if (!mmaps)
		return -1;

	mmaps->mmaps = NULL;
	mmaps->n_mmaps = 0;

	if (pid == (pid_t)-1) {
		fp = fopen("/proc/self/maps", "r");
	} else {
		(void)snprintf(buffer, sizeof(buffer), "/proc/%" PRIdMAX "/maps", (intmax_t)pid);
		fp = fopen(buffer, "r");
	}
	if (!fp)
		return -1;

	for (n_mmaps = 0; fgets(buffer, sizeof(buffer), fp);) {
		stress_mmap_t mmap;

		if (stress_mmap_get(buffer, page_size, prot_mask, false, false, &mmap) == 0)
			n_mmaps++;
	}
	if (n_mmaps == 0) {
		(void)fclose(fp);
		return -1;
	}
	mmaps->mmaps = calloc(n_mmaps, sizeof(*mmaps->mmaps));
	if (!mmaps->mmaps) {
		(void)fclose(fp);
		return -1;
	}
	if (fseek(fp, 0L, SEEK_SET) < 0) {
		free(mmaps->mmaps);
		mmaps->mmaps = NULL;
		(void)fclose(fp);
		return -1;
	}
	for (i = 0; ((i < n_mmaps) && fgets(buffer, sizeof(buffer), fp));) {
		if (stress_mmap_get(buffer, page_size, prot_mask, alloc_addrs, alloc_paths, &mmaps->mmaps[i]) == 0)
			i++;
	}
	(void)fclose(fp);
	for (i = 0; i < n_mmaps; i++) {
		register size_t j;
		stress_mmap_t *mmap = &mmaps->mmaps[i];
		uintptr_t addr;

		if (mmap->addrs)
			continue;

		mmap->addrs = (uintptr_t *)calloc(mmaps->mmaps[i].n_pages, sizeof(uintptr_t));
		if (!mmap->addrs) {
			mmaps->n_mmaps = n_mmaps;
			stress_mmaps_free(mmaps);
			mmaps->mmaps = NULL;
			mmaps->n_mmaps = 0;
			return -1;
		}

		addr = mmap->mmap_begin;
		for (j = 0; j < mmap->n_pages; j++) {
			mmap->addrs[j] = addr;
			addr += page_size;
		}
	}

	mmaps->n_mmaps = i;

	return 0;
}

/*
 *  stress_mmaps_free()
 *	free mmap mappings information
 */
void stress_mmaps_free(stress_mmaps_t *mmaps)
{
	size_t i;

	if (!mmaps)
		return;
	if (!mmaps->mmaps)
		return;

	for (i = 0; i < mmaps->n_mmaps; i++) {
		if (mmaps->mmaps[i].addrs)
			free(mmaps->mmaps[i].addrs);
		if (mmaps->mmaps[i].path)
			free(mmaps->mmaps[i].path);
	}
	free(mmaps->mmaps);
}
