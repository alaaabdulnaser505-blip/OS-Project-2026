#include <inc/lib.h>

/************************************************************************************/
//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
//TODO: [PROJECT'26.IM#2] USER HEAP - [0] GIVEN FUNCTION
int __firstTimeFlag = 1;
void uheap_init()
{
	if(__firstTimeFlag)
	{
		buddy_init();
		uheapPlaceStrategy = sys_get_uheap_strategy();
		uheapPageAllocStart = USER_HEAP_START;
		uheapPageAllocBreak = USER_HEAP_START;
		__firstTimeFlag = 0;
	}
}
/************************************************************************************/
#define uheap_pages ((USER_HEAP_MAX - USER_HEAP_START) / PAGE_SIZE)
uint32 uheap_arr[uheap_pages];
uint8 uheap_is_buddy[uheap_pages];
//==================================================================================//
//============================ REQUIRED FUNCTIONS ==================================//
//==================================================================================//

/**************************************************/
/* BLOCK ALLOCATOR */
/**************************************************/
//=================================
// [1] CREATE NEW BUDDY SPACE:
//=================================
static uint32 uheapUsedPages = 0;
#define UHEAP_HAS_HOLES() (uheapUsedPages < (uheapPageAllocBreak - uheapPageAllocStart) / PAGE_SIZE)

void* create_buddy_space()
{
	//TODO: [PROJECT'26.IM#2] USER HEAP - [1] create_buddy_space
	//Your code is here
	uint32 rn = 0, maxRun = 0,exactAddr = 0, wrst_addr = 0;
	int type = -1;
if (UHEAP_HAS_HOLES())
		for (uint32 i = uheapPageAllocStart; i < uheapPageAllocBreak; )
		{
			uint32 crr = (i - USER_HEAP_START) / PAGE_SIZE;

			if (uheap_arr[crr] == 0)
			{
				rn++;
				i += PAGE_SIZE;
			}
			else
			{
				if (rn > maxRun)
				{
					type = 2;
					maxRun = rn;
					wrst_addr = i - rn * PAGE_SIZE;
					}
				if (rn == 1)
				{
					type = 1;
					exactAddr = i - PAGE_SIZE;
					break;
				}
				i += uheap_arr[crr] * PAGE_SIZE;
				rn = 0;
			}
		}
		if (type != 1 )
		{
			if(rn>0)
			{
				if (rn == 1)
				{
					type = 1;
					exactAddr = uheapPageAllocBreak - PAGE_SIZE;
				}
				else if (rn > maxRun)
				{
					type = 2;
					maxRun = rn;
				    wrst_addr = uheapPageAllocBreak - rn * PAGE_SIZE;
				}
			}
		}

		uint32 va;
		if (type == 1)
		{
			va = exactAddr;
		}
		else if (type == 2)
		{
			va = wrst_addr;
		}
		else
		{
			if (USER_HEAP_MAX - uheapPageAllocBreak < PAGE_SIZE)
				return NULL;

			va = uheapPageAllocBreak;
			uheapPageAllocBreak += PAGE_SIZE;
		}
		uint32 pg = (va - USER_HEAP_START) / PAGE_SIZE;
		sys_allocate_user_mem(va, PAGE_SIZE);
		uheap_arr[pg] = 1;
		uheap_is_buddy[pg] = 1;
		uheapUsedPages++;
		return (void*)va;

	//Comment the following line
	//panic("create_buddy_space() is not implemented yet...!!");
}
//=================================
// [2] DELETE EXISTING BUDDY SPACE:
//=================================
void  delete_buddy_space(void *va)
{
	//TODO: [PROJECT'26.IM#2] USER HEAP - [2] delete_buddy_space
	//Your code is here
	uint32 adr = ROUNDDOWN((uint32)va, PAGE_SIZE), pg = (adr - USER_HEAP_START) / PAGE_SIZE;

	if (!uheap_is_buddy[pg])
		return;
	if (adr >= uheapPageAllocBreak || adr < uheapPageAllocStart  )
		return;

	uheap_is_buddy[pg] = 0,uheap_arr[pg] = 0;
	uheapUsedPages--;
	sys_free_user_mem(adr, PAGE_SIZE);

	if (adr + PAGE_SIZE == uheapPageAllocBreak)
	{
		uint32 new_break = uheapPageAllocStart, below = adr;
		while (below > uheapPageAllocStart)
		{
				below -= PAGE_SIZE;
				uint32 cnt = uheap_arr[(below - USER_HEAP_START) / PAGE_SIZE];
				if (cnt != 0)
				{
					new_break = below + cnt * PAGE_SIZE;
					break;
				}
			}
			uheapPageAllocBreak = new_break;
		}
	//Comment the following line
	//panic("delete_buddy_space() is not implemented yet...!!");
}

/**************************************************/
/* PAGE ALLOCATOR */
/**************************************************/
//=================================
// [3] ALLOCATE SPACE IN USER HEAP:
//=================================

void* malloc(uint32 size)
{
	//==============================================================
	//DON'T CHANGE THIS CODE========================================
	uheap_init();
	if (size == 0) return NULL ;
	//==============================================================
	//TODO: [PROJECT'26.IM#2] USER HEAP - [3] malloc
	//Your code is here
	uint32 center=0,max_center=0,start_address=0,address_of_max;
	uint32 num_of_pages=ROUNDUP(size,PAGE_SIZE)/PAGE_SIZE;
	int type=-1;
	if(size<=DYN_ALLOC_MAX_BLOCK_SIZE-META_DATA_SIZE)
		{
			return alloc_block(size);
		}
	if (UHEAP_HAS_HOLES())
	for(uint32 i=uheapPageAllocStart;i<uheapPageAllocBreak;)
		{
			if(uheap_arr[(i-USER_HEAP_START)/PAGE_SIZE]==0)
			{
				center++;
				i+=PAGE_SIZE;
			}
			else
			{
				if(center==num_of_pages)
				{
					start_address=i-(center*PAGE_SIZE);
					type=1;
					break;
				}
				else
				{
					if(center>max_center && center>num_of_pages)
					{
						max_center=center;
						type=2;
						address_of_max=i-(max_center*PAGE_SIZE);
					}
					center=0;
					i+=(uheap_arr[(i-USER_HEAP_START)/PAGE_SIZE]*PAGE_SIZE);
				}
			}
		}
		uint32 actual_address;
		if(type == 1)
		{
			actual_address=start_address;
		}
		else if(type == 2)
		{
			actual_address=address_of_max;
		}
		else if(num_of_pages<=(USER_HEAP_MAX-uheapPageAllocBreak)/PAGE_SIZE)
		{
			actual_address=uheapPageAllocBreak;
			type=3;
			uheapPageAllocBreak+=(num_of_pages*PAGE_SIZE);
		}

		if(type != -1)
		{
			uheap_arr[(actual_address-USER_HEAP_START)/PAGE_SIZE]=num_of_pages;
			uheapUsedPages+=num_of_pages;
			sys_allocate_user_mem(actual_address,size);
			return (void*)actual_address;
		}
		return NULL;

	//Comment the following line
	//panic("malloc() is not implemented yet...!!");
}

//=================================
// [4] FREE SPACE FROM USER HEAP:
//=================================
void free(void* virtual_address)
{
	//TODO: [PROJECT'26.IM#2] USER HEAP - [5] free
	//Your code is here
	uint32 virtualAddress = (uint32)virtual_address;
		if(virtualAddress >= uheapPageAllocStart && virtualAddress < uheapPageAllocBreak )
		{
			virtualAddress=ROUNDDOWN(virtualAddress,PAGE_SIZE);
			if (uheap_is_buddy[(virtualAddress-USER_HEAP_START)/PAGE_SIZE])
			{
				free_block(virtual_address);
				return;
			}
			uint32 size=uheap_arr[(virtualAddress-USER_HEAP_START)/PAGE_SIZE]*PAGE_SIZE;
			if(size==0)
			{
				return;
			}
			uheap_arr[(virtualAddress-USER_HEAP_START)/PAGE_SIZE]=0;
			uheapUsedPages-=size/PAGE_SIZE;
			if (virtualAddress == uheapPageAllocBreak-size)
			{
				uheapPageAllocBreak=virtualAddress;
				int size=-1;
				uint32 below_add=uheapPageAllocBreak,thelastone=0;
				while (below_add > uheapPageAllocStart)
				{
					below_add-=PAGE_SIZE;
				   if(uheap_arr[(below_add-USER_HEAP_START)/PAGE_SIZE] != 0)
				   {
					   thelastone=below_add;
					   size=uheap_arr[(below_add-USER_HEAP_START)/PAGE_SIZE]*PAGE_SIZE;
					   break;
				   }
				}
				if(size == -1)
				{
					uheapPageAllocBreak=uheapPageAllocStart;
				}
				else
				{

					uheapPageAllocBreak=thelastone+size;
				}
			}
			sys_free_user_mem(virtualAddress,size);
		}
		else
		{
			panic("invalid address");
		}

	//Comment the following line
	//panic("free() is not implemented yet...!!");
}

//=================================
// [5] ALLOCATE SHARED VARIABLE:
//=================================
void* smalloc(char *sharedVarName, uint32 size, uint8 isWritable)
{
	//==============================================================
	//DON'T CHANGE THIS CODE========================================
	uheap_init();
	if (size == 0) return NULL ;
	//==============================================================

	//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [3] smalloc
	//Your code is here
	//Comment the following line
	panic("smalloc() is not implemented yet...!!");
}

//========================================
// [6] SHARE ON ALLOCATED SHARED VARIABLE:
//========================================
void* sget(int32 ownerEnvID, char *sharedVarName)
{
	//==============================================================
	//DON'T CHANGE THIS CODE========================================
	uheap_init();
	//==============================================================

	//TODO: [PROJECT'26.IM#6] SHARED MEMORY - [5] sget
	//Your code is here
	//Comment the following line
	panic("sget() is not implemented yet...!!");
}


//==================================================================================//
//============================== BONUS FUNCTIONS ===================================//
//==================================================================================//
//=================================
// FREE SHARED VARIABLE:
//=================================
void sfree(void* virtual_address)
{
	//TODO: [PROJECT'26.BONUS#4] EXIT #2 - [3] Free Shared Variables (sfree)
	//Your code is here
	//Comment the following line
	panic("sfree() is not implemented yet...!!");
}
