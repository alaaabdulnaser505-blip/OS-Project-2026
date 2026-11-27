/*
 * fault_handler.c
 *
 *  Created on: Oct 12, 2022
 *      Author: HP
 */

#include "trap.h"
#include <kern/proc/user_environment.h>
#include <kern/cpu/sched.h>
#include <kern/cpu/cpu.h>
#include <kern/disk/pagefile_manager.h>
#include <kern/mem/memory_manager.h>
#include <kern/mem/kheap.h>

//2014 Test Free(): Set it to bypass the PAGE FAULT on an instruction with this length and continue executing the next one
// 0 means don't bypass the PAGE FAULT
uint8 bypassInstrLength = 0;

//===============================
// REPLACEMENT STRATEGIES
//===============================
//2020
void setPageReplacmentAlgorithmLRU(int LRU_TYPE)
{
	assert(LRU_TYPE == PG_REP_LRU_TIME_APPROX || LRU_TYPE == PG_REP_LRU_LISTS_APPROX);
	_PageRepAlgoType = LRU_TYPE ;
}
void setPageReplacmentAlgorithmCLOCK(){_PageRepAlgoType = PG_REP_CLOCK;}
void setPageReplacmentAlgorithmFIFO(){_PageRepAlgoType = PG_REP_FIFO;}
void setPageReplacmentAlgorithmModifiedCLOCK(){_PageRepAlgoType = PG_REP_MODIFIEDCLOCK;}
/*2018*/ void setPageReplacmentAlgorithmDynamicLocal(){_PageRepAlgoType = PG_REP_DYNAMIC_LOCAL;}
/*2021*/ void setPageReplacmentAlgorithmNchanceCLOCK(int PageWSMaxSweeps){_PageRepAlgoType = PG_REP_NchanceCLOCK;  page_WS_max_sweeps = PageWSMaxSweeps;}
/*2024*/ void setFASTNchanceCLOCK(bool fast){ FASTNchanceCLOCK = fast; };
/*2025*/ void setPageReplacmentAlgorithmOPTIMAL(){ _PageRepAlgoType = PG_REP_OPTIMAL; };

//2020
uint32 isPageReplacmentAlgorithmLRU(int LRU_TYPE){return _PageRepAlgoType == LRU_TYPE ? 1 : 0;}
uint32 isPageReplacmentAlgorithmCLOCK(){if(_PageRepAlgoType == PG_REP_CLOCK) return 1; return 0;}
uint32 isPageReplacmentAlgorithmFIFO(){if(_PageRepAlgoType == PG_REP_FIFO) return 1; return 0;}
uint32 isPageReplacmentAlgorithmModifiedCLOCK(){if(_PageRepAlgoType == PG_REP_MODIFIEDCLOCK) return 1; return 0;}
/*2018*/ uint32 isPageReplacmentAlgorithmDynamicLocal(){if(_PageRepAlgoType == PG_REP_DYNAMIC_LOCAL) return 1; return 0;}
/*2021*/ uint32 isPageReplacmentAlgorithmNchanceCLOCK(){if(_PageRepAlgoType == PG_REP_NchanceCLOCK) return 1; return 0;}
/*2021*/ uint32 isPageReplacmentAlgorithmOPTIMAL(){if(_PageRepAlgoType == PG_REP_OPTIMAL) return 1; return 0;}

//===============================
// PAGE BUFFERING
//===============================
void enableModifiedBuffer(uint32 enableIt){_EnableModifiedBuffer = enableIt;}
uint8 isModifiedBufferEnabled(){  return _EnableModifiedBuffer ; }

void enableBuffering(uint32 enableIt){_EnableBuffering = enableIt;}
uint8 isBufferingEnabled(){  return _EnableBuffering ; }

void setModifiedBufferLength(uint32 length) { _ModifiedBufferLength = length;}
uint32 getModifiedBufferLength() { return _ModifiedBufferLength;}

//===============================
// FAULT HANDLERS
//===============================

//==================
// [0] INIT HANDLER:
//==================
void fault_handler_init()
{
	//setPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX);
	setPageReplacmentAlgorithmFIFO();
}
//==================
// [1] MAIN HANDLER:
//==================
/*2022*/
uint32 last_eip = 0;
uint32 before_last_eip = 0;
uint32 last_fault_va = 0;
uint32 before_last_fault_va = 0;
int8 num_repeated_fault  = 0;
extern uint32 sys_calculate_free_frames() ;

struct Env* last_faulted_env = NULL;
void fault_handler(struct Trapframe *tf)
{
	/******************************************************/
	// Read processor's CR2 register to find the faulting address
	uint32 fault_va = rcr2();
	//cprintf("************Faulted VA = %x************\n", fault_va);
	//	print_trapframe(tf);
	/******************************************************/

	//If same fault va for 3 times, then panic
	//UPDATE: 3 FAULTS MUST come from the same environment (or the kernel)
	struct Env* cur_env = get_cpu_proc();

	if (last_fault_va == fault_va && last_faulted_env == cur_env)
	{
		num_repeated_fault++ ;
		if (num_repeated_fault == 3)
		{
			print_trapframe(tf);
			panic("Failed to handle fault! fault @ at va = %x from eip = %x causes va (%x) to be faulted for 3 successive times\n", before_last_fault_va, before_last_eip, fault_va);
		}
	}
	else
	{
		before_last_fault_va = last_fault_va;
		before_last_eip = last_eip;
		num_repeated_fault = 0;
	}
	last_eip = (uint32)tf->tf_eip;
	last_fault_va = fault_va ;
	last_faulted_env = cur_env;
	/******************************************************/

	//2017: Check stack overflow for Kernel
	int userTrap = 0;
	if ((tf->tf_cs & 3) == 3) {
		userTrap = 1;
	}

	if (!userTrap)
	{
		struct CpuInfo* c = mycpu();
		//cprintf("trap from KERNEL\n");
		if (cur_env && fault_va >= (uint32)cur_env->kstack && fault_va < (uint32)cur_env->kstack + PAGE_SIZE)
			panic("User Kernel Stack: overflow exception!");
		else if (fault_va >= (uint32)c->stack && fault_va < (uint32)c->stack + PAGE_SIZE)
			panic("Sched Kernel Stack of CPU #%d: overflow exception!", c - cpus);
#if USE_KHEAP
		if (fault_va >= KERNEL_HEAP_MAX)
			panic("Kernel: heap overflow exception!");
#endif
	}
	//2017: Check stack underflow for User
	else
	{
		//cprintf("trap from USER\n");
		if (fault_va >= USTACKTOP && fault_va < USER_TOP)
			panic("User: stack underflow exception!");
	}

	//get a pointer to the environment that caused the fault at runtime
	struct Env* faulted_env = cur_env;
	if (faulted_env == NULL)
	{
		cprintf("\nFaulted VA = %x\n", fault_va);
		print_trapframe(tf);
		panic("faulted env == NULL!");
	}
	//check the faulted address, is it a table or not ?
	//If the directory entry of the faulted address is NOT PRESENT then
	if ( (faulted_env->env_page_directory[PDX(fault_va)] & PERM_PRESENT) != PERM_PRESENT)
	{
		// we have a table fault =============================================================
		//		cprintf("[%s] user TABLE fault va %08x\n", curenv->prog_name, fault_va);
		//		print_trapframe(tf);

		faulted_env->tableFaultsCounter ++ ;

		//cprintf("table fault @va = %x, from env %s - %d\n", fault_va, faulted_env->prog_name, faulted_env->env_id);
		//print_trapframe(tf);

		table_fault_handler(faulted_env, fault_va);
	}
	else
	{
		if (userTrap)
		{
			/*============================================================================================*/
			//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [11] Check for invalid pointers
			//(e.g. pointing to unmarked user heap page, kernel or wrong access rights),
			//your code is here
			if (CHECK_IF_KERNEL_ADDRESS(fault_va))
				env_exit();

			int faultedPagePerms = pt_get_page_permissions(faulted_env->env_page_directory, fault_va);

			if (fault_va >= USER_HEAP_START && fault_va < USER_HEAP_MAX &&
					(faultedPagePerms == -1 || (faultedPagePerms & PERM_UHPAGE) == 0))
				env_exit();

			if (faultedPagePerms != -1 && (faultedPagePerms & PERM_PRESENT) &&
					((faultedPagePerms & PERM_WRITEABLE) == 0 || (faultedPagePerms & PERM_USER) == 0))
				env_exit();

			/*============================================================================================*/
		}

		/*2022: Check if fault due to Access Rights */
		int perms = pt_get_page_permissions(faulted_env->env_page_directory, fault_va);
		if (perms & PERM_PRESENT)
			panic("Page @va=%x is exist! page fault due to violation of ACCESS RIGHTS\n", fault_va) ;
		/*============================================================================================*/

		// we have normal page fault =============================================================
		faulted_env->pageFaultsCounter ++ ;

//		cprintf("[%08s] user PAGE fault va %08x\n", faulted_env->prog_name, fault_va);
//		cprintf("\nPage working set BEFORE fault handler...\n");
//		env_page_ws_print(faulted_env);
		//int ffb = sys_calculate_free_frames();

		if(isBufferingEnabled())
		{
			__page_fault_handler_with_buffering(faulted_env, fault_va);
		}
		else
		{
			page_fault_handler(faulted_env, fault_va);
		}

		//2026: IF SUCCESSFULLY HANDLE THE FAULT, RESET THE REPETITION VALUE (Bug is handled el7 :))
		//To avoid considering 3 successive SUCCESSFUL faults on same page as an error
		{
			num_repeated_fault = 0;
			last_eip = 0;
			before_last_eip = 0;
			last_fault_va = 0;
			before_last_fault_va = 0;
		}
//		cprintf("\nPage working set AFTER fault handler...\n");
//		env_page_ws_print(faulted_env);
		//		int ffa = sys_calculate_free_frames();
		//		cprintf("fault handling @%x: difference in free frames (after - before = %d)\n", fault_va, ffa - ffb);
	}

	/*************************************************************/
	//Refresh the TLB cache
	tlbflush();
	/*************************************************************/
}


//=========================
// [2] TABLE FAULT HANDLER:
//=========================
void table_fault_handler(struct Env * curenv, uint32 fault_va)
{
	//cprintf("table_fault_handler @%x\n", fault_va);
	//panic("table_fault_handler() is not implemented yet...!!");
	//Check if it's a stack page
	uint32* ptr_table;
#if USE_KHEAP
	{
		ptr_table = create_page_table(curenv->env_page_directory, (uint32)fault_va);
	}
#else
	{
		__static_cpt(curenv->env_page_directory, (uint32)fault_va, &ptr_table);
	}
#endif
}

//=========================
// [3] PAGE FAULT HANDLER:
//=========================
/* Calculate the number of page faults according th the OPTIMAL replacement strategy
 * Given:
 * 	1. Initial Working Set List (that the process started with)
 * 	2. Max Working Set Size
 * 	3. Page References List (contains the stream of referenced VAs till the process finished)
 *
 * 	IMPORTANT: This function SHOULD NOT change any of the given lists
 */
int get_optimal_num_faults(struct WS_List *initWorkingSet, int maxWSSize, struct PageRef_List *pageReferences)
{
	panic("get_optimal_num_faults() is not implemented yet...!!");
}

static void t7meelPage(struct Env * page, uint32  address)
{
	int pageResult = alloc_page(page->env_page_directory, address , PERM_USER | PERM_WRITEABLE, 0);
			if (pageResult == E_NO_MEM)
				panic("no memory for faulted page");

			pageResult = pf_read_env_page(page, (void*)address );

			if (pageResult == E_PAGE_NOT_EXIST_IN_PF)
			{
				// bndwr 3leha fl stack w heap first lw msh tb3hm unmap
				bool isStackPage = (address  >= USTACKBOTTOM && address < USTACKTOP);
				bool isHeapPage = (address  >= USER_HEAP_START && address < USER_HEAP_MAX);
				if (isStackPage || isHeapPage)
				{
					memset((void*)address , 0, PAGE_SIZE);
					pt_set_page_permissions(page->env_page_directory, address , 0, PERM_MODIFIED);
				}
				else
				{
					unmap_frame(page->env_page_directory, address);
					env_exit();
				}
			}
}


static void Ems7Page(struct Env* page, uint32 address)
{
	int permissions = pt_get_page_permissions(page->env_page_directory, address);
	if (permissions >= 0 && (permissions & PERM_MODIFIED))
	{
		uint32* PageTablePtr = NULL;
		struct FrameInfo* frame = get_frame_info(page->env_page_directory, address, &PageTablePtr);
		if (frame != NULL && pf_update_env_page(page, address, frame) != 0) //m3rfsh yktb fl page file
			panic("failed to save modified page");
	}
	unmap_frame(page->env_page_directory, address);
}



void page_fault_handler(struct Env * faulted_env, uint32 fault_va)
{
#if USE_KHEAP
	struct WorkingSetElement *victimWSElement = NULL;
	uint32 activeWSSize = LIST_SIZE(&(faulted_env->page_WS_active_list));
	uint32 secondWSSize = LIST_SIZE(&(faulted_env->page_WS_second_list));
#else
	int iWS =faulted_env->page_last_WS_index;
	uint32 activeWSSize = env_page_ws_get_size(faulted_env);
#endif
	if(activeWSSize + secondWSSize < (faulted_env->page_WS_max_size))
	{
		if(isPageReplacmentAlgorithmFIFO())
		{
			//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [12] Placement
			//Your code is here
			//Comment the following line
			//panic("page_fault_handler().FIFO PLACEMENT is not implemented yet...!!");
			uint32 FaultVA  = ROUNDDOWN(fault_va, PAGE_SIZE);

			t7meelFaultPage(faulted_env,FaultVA);

			struct WorkingSetElement* newElement = env_page_ws_list_create_element(faulted_env, FaultVA);
			
			LIST_INSERT_TAIL(&(faulted_env->page_WS_active_list), newElement);

			int total_workingSet_Size=  
					LIST_SIZE(&(faulted_env->page_WS_active_list)) 
					+ LIST_SIZE(&(faulted_env->page_WS_second_list));
			
			//lw el working set full 5ly page_last_WS_element y point 31a awl element lw msh full 5leha NULL
			if (total_workingSet_Size == faulted_env->page_WS_max_size)
				faulted_env->page_last_WS_element = LIST_FIRST(&(faulted_env->page_WS_active_list));
			else
				faulted_env->page_last_WS_element = NULL;


		}
		else if(isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
			//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [2] LRU Placement
			//Your code is here

			uint32 FaultVA = ROUNDDOWN(fault_va, PAGE_SIZE);
			int activeMax = faulted_env->page_WS_max_size - faulted_env->page_2nd_WS_size;

			struct WorkingSetElement* ElementHyt7at = NULL;

			struct WorkingSetElement* ElementL2enah = NULL;
			struct WorkingSetElement* cur = NULL;

			// 3ayz t3rf meen elly fault hd mwgood fl 2nd list wla hd gdeed
			LIST_FOREACH(cur,&(faulted_env->page_WS_second_list),WorkingSetElement)
			{
				if(ROUNDDOWN(cur->virtual_address,PAGE_SIZE)==FaultVA)
				{
					ElementL2enah= cur;
					break;
				}
			}


			if(ElementL2enah != NULL)
			{
				// 2msh el secondListElement mn second w insert in active head (don't forget to set present)
				LIST_REMOVE(&(faulted_env->page_WS_second_list), ElementL2enah);
				pt_set_page_permissions(faulted_env->env_page_directory, ElementL2enah->virtual_address, PERM_PRESENT , 0 );
				ElementHyt7at = ElementL2enah;
			}
			else
			{
				// e3ml el page w 7tha fl active
				t7meelPage(faulted_env,FaultVA);
				ElementHyt7at = env_page_ws_list_create_element(faulted_env, FaultVA);
			}

			//lw el active full 2msh el overflow mn active w insert in second head (don't forget to clear present)
			if(LIST_SIZE(&(faulted_env->page_WS_active_list)) >= activeMax )
			{
				struct WorkingSetElement * overflow = LIST_LAST(&(faulted_env->page_WS_active_list));
				LIST_REMOVE(&(faulted_env->page_WS_active_list), overflow);
				pt_set_page_permissions(faulted_env->env_page_directory, overflow->virtual_address, 0 , PERM_PRESENT);
				LIST_INSERT_HEAD(&(faulted_env->page_WS_second_list), overflow);
			}

			LIST_INSERT_HEAD(&(faulted_env->page_WS_active_list), ElementHyt7at);

			// keep track ll page_last_WS_element
			if(LIST_SIZE(&(faulted_env->page_WS_active_list))+ LIST_SIZE(&(faulted_env->page_WS_second_list)) == faulted_env->page_WS_max_size)
			{
				faulted_env->page_last_WS_element = LIST_FIRST(&(faulted_env->page_WS_active_list));
			}
			else
			{
				faulted_env->page_last_WS_element = NULL;
			}
			
			//Comment the following line
			//panic("page_fault_handler().LRU PLACEMENT is not implemented yet...!!");
		}
	}
	else
	{
		if (isPageReplacmentAlgorithmFIFO())
		{
			//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [1] FIFO Replacement
			//Your code is here
			uint32 FaultVA = ROUNDDOWN(fault_va, PAGE_SIZE);

			//el victim = el page elly page_last_WS_element by4awer 3aleha
			victimWSElement = faulted_env->page_last_WS_element;
			// el condition de mlhash lazma bs 27tiaty
			if (victimWSElement == NULL)
				victimWSElement = LIST_FIRST(&(faulted_env->page_WS_active_list));

			//write el victim lel page file law modified, w unmap it
			Ems7Page(faulted_env, victimWSElement->virtual_address);

			//load el faulted page f nafs el element
			t7meelPage(faulted_env, FaultVA);
			victimWSElement->virtual_address = FaultVA;
			victimWSElement->sweeps_counter = 0;
			victimWSElement->time_stamp = 0;

			//page_last_WS_element byfdal ykhod el element elly ba3do, w law a5er element yrga3 le awel element
			struct WorkingSetElement* ellyB3do = LIST_NEXT(victimWSElement);
			if (ellyB3do == NULL)
				ellyB3do = LIST_FIRST(&(faulted_env->page_WS_active_list));

			faulted_env->page_last_WS_element = ellyB3do;


			
			//Comment the following line
			//panic("page_fault_handler().FIFO REPLACEMENT is not implemented yet...!!");
		}
		else if (isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
			//TODO: [PROJECT'26.IM#1] FAULT HANDLER II - [3] LRU Replacement
			//Your code is here

			uint32 FaultVA = ROUNDDOWN(fault_va, PAGE_SIZE);
			int activeMax = faulted_env->page_WS_max_size - faulted_env->page_2nd_WS_size;

			struct WorkingSetElement* ElementHyt7at = NULL;
			struct WorkingSetElement* ElementL2enah = NULL;
			struct WorkingSetElement* cur = NULL;

			// 3ayz t3rf meen elly fault hd mwgood fl 2nd list wla hd gdeed
			LIST_FOREACH(cur,&(faulted_env->page_WS_second_list),WorkingSetElement)
			{
				if(ROUNDDOWN(cur->virtual_address,PAGE_SIZE)==FaultVA)
				{
					ElementL2enah= cur;
					break;
				}
			}

			if(ElementL2enah != NULL)
			{
				// 2msh el secondListElement mn second w insert in active head (don't forget to set present)
				LIST_REMOVE(&(faulted_env->page_WS_second_list), ElementL2enah);
				pt_set_page_permissions(faulted_env->env_page_directory, ElementL2enah->virtual_address, PERM_PRESENT , 0 );
				ElementHyt7at = ElementL2enah;
			}
			else
			{
				if(LIST_SIZE(&(faulted_env->page_WS_second_list)) > 0)
				{
					victimWSElement = LIST_LAST(&(faulted_env->page_WS_second_list));
					LIST_REMOVE(&(faulted_env->page_WS_second_list), victimWSElement);
				}
				else
				{
					victimWSElement = LIST_LAST(&(faulted_env->page_WS_active_list));
					LIST_REMOVE(&(faulted_env->page_WS_active_list), victimWSElement);
				}

				Ems7Page(faulted_env, victimWSElement-> virtual_address);

				kfree(victimWSElement);
				// e3ml el page w 7tha fl active
				t7meelPage(faulted_env,FaultVA);
				ElementHyt7at = env_page_ws_list_create_element(faulted_env, FaultVA);
			}



			//lw el active full 2msh el overflow mn active w insert in second head (don't forget to clear present)
			if(LIST_SIZE(&(faulted_env->page_WS_active_list)) >= activeMax )
			{
				struct WorkingSetElement * overflow = LIST_LAST(&(faulted_env->page_WS_active_list));
				LIST_REMOVE(&(faulted_env->page_WS_active_list), overflow);
				pt_set_page_permissions(faulted_env->env_page_directory, overflow->virtual_address, 0 , PERM_PRESENT);
				LIST_INSERT_HEAD(&(faulted_env->page_WS_second_list), overflow);
			}


			LIST_INSERT_HEAD(&(faulted_env->page_WS_active_list), ElementHyt7at);
			// keep track ll page_last_WS_element
			faulted_env->page_last_WS_element = LIST_FIRST(&(faulted_env->page_WS_active_list));

			
			//Comment the following line
			//panic("page_fault_handler().LRU REPLACEMENT is not implemented yet...!!");
		}
	}

}

void __page_fault_handler_with_buffering(struct Env * curenv, uint32 fault_va)
{
	panic("this function is not required...!!");
}



