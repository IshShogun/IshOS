#include <stdint.h>
#include <stdio.h>
#include <utils/limine.h>
#include <mem/paging.h>
#include <mem/alloc/bump.h>
#include <panic.h>
#include <utils/lists.h>
#include <utils/math.h>
#include <mem/alloc/buddy.h>
#include <mem/pfndb.h>


bb_instance_t buddy_instance;

uint64_t init_bb_range(uint64_t pfn, uint64_t order, struct limine_memmap_response *memmap){
	//now i set flags and add to freelist in useable ram.
	uint64_t buddy_pfn = FROM_HHDM(pfndb.base_page) >> 12U;
	uint64_t bump_pfn = (ALIGN_UP(memmap->entries[bump_entry]->base) >> 12U) + bump_page_offset;

	page_t *page = pfndb.base_page + pfn;

	//page table reserved
	if(pfn < bump_pfn){
		page->flags = 0;
		page->order = 0;
		return 1;
	} 

	//buddy page array reserved
	if(buddy_pfn >= pfn && buddy_pfn <= pfn + (1 << order)){
		for(int i = pfn; i < buddy_pfn ; i++){
			page_t *page = pfndb.base_page + i;
			page->order = 0;
			page->flags = ROOT_FLAG | FREE_FLAG;
			list_head_insert_after(&page->siblings, &buddy_instance.free_area[0].free_list);
			buddy_instance.free_area[0].n_free++;
		}

		uint64_t n_pages_for_buddy = pfndb.total_pages * sizeof(page_t) >> 12U;
		for(int i = 0; i < n_pages_for_buddy; i++){
			page_t *page = pfndb.base_page + buddy_pfn + i;
			page->order = 0;
			page->flags = 0;
		}

		return (buddy_pfn - pfn) + n_pages_for_buddy;
	}


	page->order = order;
	page->flags = ROOT_FLAG | FREE_FLAG;
	list_head_insert_after(&page->siblings, &buddy_instance.free_area[order].free_list);
	buddy_instance.free_area[order].n_free++;
	
	return (1 << order);
}



void bb_instance_init(struct limine_memmap_response *memmap){
	for(int i = 0; i <= MAX_BB_ORDER; i++){
		bb_area_t *area = &buddy_instance.free_area[i];
		list_head_init(&area->free_list);
	}

	for(uint64_t i = 0; i < memmap->entry_count; i++){
		struct limine_memmap_entry *entry =  memmap->entries[i];
		if(entry->type != LIMINE_MEMMAP_USABLE)
			continue;

		uint64_t base_pfn = ALIGN_UP(entry->base) >> 12U;
		uint64_t end_pfn = ALIGN_DOWN(entry->base + entry->length) >> 12U;

		uint64_t pfn = base_pfn;
		while(pfn < end_pfn){
			uint64_t max_fit = log2(end_pfn - pfn); 
			uint64_t alignment = get_alignment(pfn); 			
			uint64_t order = min(MAX_BB_ORDER, min(max_fit, alignment)); 
			uint64_t frames_initaliseed = init_bb_range(pfn, order, memmap);

			pfn += frames_initaliseed;
		}
	}

	log_debug("buddy initalised");
}

uint64_t bb_alloc(uint64_t size){
	uint64_t order = (log2(size) + 1) >> 12U;
	
	if(order > MAX_BB_ORDER)
		panic("tf why is your memory alloc request so big");

	bb_area_t *area = &buddy_instance.free_area[order];
	if(list_head_empty(&area->free_list)){
		//split bigger block if available
		uint64_t c_order = order + 1;
		bb_area_t *h_area;
		while(c_order <= MAX_BB_ORDER){
			//chekc if htey have somehting free
			h_area = &buddy_instance.free_area[c_order];
			if(!list_head_empty(&area->free_list))
				break;

			c_order++;
		}

		if(list_head_empty(&h_area->free_list))
				panic("mem alloc error: no area found");
	
		//split this up
		page_t *base_page = get_page_struct_from_list_head(h_area->free_list.next);
		list_head_remove(&base_page->siblings);
		page_t *page = base_page;
		while(page < base_page + (1 << c_order)){
			page->order = order;
			page->flags = FREE_FLAG | ROOT_FLAG;
			list_head_insert_after(&page->siblings,&area->free_list);
			area->n_free++;
			page += (1 << order);
		} 
	}

	page_t *page = get_page_struct_from_list_head(area->free_list.next);
	page->flags &= ~FREE_FLAG;
	list_head_remove(area->free_list.next);
	area->n_free--;
	return TO_HHDM(get_phys_addr_from_page_struct(page));
}


void bb_free(uint64_t vaddress){
	//coalese blocks with buddies if applicable
	page_t *base_page = pfndb.base_page + (FROM_HHDM(vaddress) >> 12U);
	//xor here flips the pfn order bit. if it was 1 -> 0, and 0->1 so it finds teh buddy. --> would like to merge until no buddy is free.
	uint64_t c_order = base_page->order;
	page_t *page = base_page;
	while(c_order <= MAX_BB_ORDER){
		uint64_t pfn = (page - pfndb.base_page);
		uint64_t buddy_pfn = pfn ^ (1 << c_order);

		page_t *buddy_page = pfndb.base_page + buddy_pfn;
		if(buddy_page->order == c_order && buddy_page->flags & FREE_FLAG && buddy_page->flags & ROOT_FLAG){
			buddy_page->flags &= ~ROOT_FLAG;
			page->flags &= ~ROOT_FLAG;

			list_head_remove(&page->siblings);
			list_head_remove(&buddy_page->siblings);
			//is buddy page free and root? if so coalese
			page = pfndb.base_page + min(pfn, buddy_pfn);
			c_order++;
			continue;
		}
		break;
	}

	page->flags |= ROOT_FLAG;
	page->flags |= FREE_FLAG;
	page->order = c_order;
	bb_area_t *area = &buddy_instance.free_area[c_order];
	list_head_insert_after(&page->siblings, &area->free_list);
	area->n_free++;
}
