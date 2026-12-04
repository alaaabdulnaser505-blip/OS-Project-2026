/* See COPYRIGHT for copyright information. */

#include <inc/x86.h>
#include <inc/mmu.h>
#include <inc/error.h>
#include <inc/string.h>
#include <inc/assert.h>
#include <inc/elf.h>
#include <inc/dynamic_allocator.h>
#include <inc/queue.h>

#include <kern/proc/user_environment.h>
#include <kern/trap/trap.h>
#include <kern/trap/fault_handler.h>
#include <kern/cmd/command_prompt.h>
#include <kern/cpu/sched.h>
#include <kern/cpu/cpu.h>
#include <kern/cpu/lapic.h>
#include <kern/disk/pagefile_manager.h>
#include <kern/mem/kheap.h>
#include <kern/mem/memory_manager.h>
#include <kern/mem/shared_memory_manager.h>
#include <kern/conc/bigkernellock.h>
#include <kern/ipc/ipc.h>
#include <inc/ipc.h>

/******************************/
/* DATA & DECLARATIONS */
/******************************/

struct Env* envs = NULL;		// All environments

static struct Env_list env_free_list;	// Free Environment list

//Contains information about each program segment (e.g. start address, size, virtual address...)
//It will be used below in "env_create" to load each program segment into the user environment

struct ProgramSegment {
	uint8 *ptr_start;
	uint32 size_in_file;
	uint32 size_in_memory;
	uint8 *virtual_address;

	// for use only with PROGRAM_SEGMENT_FOREACH
	uint32 segment_id;
};

// Used inside the PROGRAM_SEGMENT_FOREACH macro to get the first program segment
// and then iterate on the next ones
struct ProgramSegment* PROGRAM_SEGMENT_NEXT(struct ProgramSegment* seg, uint8* ptr_program_start);
struct ProgramSegment PROGRAM_SEGMENT_FIRST( uint8* ptr_program_start);

// Used inside "env_create" function to get information about each program segment inside the user program
#define	PROGRAM_SEGMENT_FOREACH(Seg, ptr_program_start)					\
		struct ProgramSegment* first; \
		struct ProgramSegment tmp; \
		tmp = (PROGRAM_SEGMENT_FIRST(ptr_program_start));	 \
		first = &tmp; \
		if(first->segment_id == -1) first = NULL;\
		Seg = first; \
		for (;				\
		Seg;							\
		Seg = PROGRAM_SEGMENT_NEXT(Seg,ptr_program_start) )

// Helper functions to be used below
int allocate_environment(struct Env** e);
void free_environment(struct Env* e);
void * create_user_directory();
/*2024*/
void* create_user_kern_stack(uint32* ptr_user_page_directory);
void delete_user_kern_stack(struct Env* e);
//======================
static int program_segment_alloc_map_copy_workingset(struct Env *e, struct ProgramSegment* seg, uint32* allocated_pages, uint32 remaining_ws_pages, uint32* lastTableNumber);
void initialize_environment(struct Env* e, uint32* ptr_user_page_directory, unsigned int phys_user_page_directory);
void complete_environment_initialization(struct Env* e);
void set_environment_entry_point(struct Env* e, uint8* ptr_program_start);

///=========================================================

//=================================================================================//
//============================ END DATA & DECLARATIONS ============================//
//=================================================================================//

/******************************/
/* MAIN FUNCTIONS */
/******************************/


//==============================
// 0) INITIALIZE THE ENVS LIST:
//==============================
// Mark all environments in 'envs' as free, set their env_ids to 0,
// and insert them into the env_free_list.
// Insert in reverse order, so that the first call to allocate_environment()
// returns envs[0].
//
void env_init(void)
{
	int iEnv = NENV-1;
	for(; iEnv >= 0; iEnv--)
	{
		envs[iEnv].env_status = ENV_FREE;
		envs[iEnv].env_id = 0;
		LIST_INSERT_HEAD(&env_free_list, &envs[iEnv]);
	}
}

//=====================================
// 1) Load GDT and segment descriptors:
//=====================================
//
void
env_init_percpu(void)
{
	pushcli();	//disable interrupt
	{
		lgdt(mycpu()->gdt, sizeof(mycpu()->gdt));

		// The kernel never uses GS or FS, so we leave those set to
		// the user data segment.
		asm volatile("movw %%ax,%%gs" : : "a" (GD_UD|3));
		asm volatile("movw %%ax,%%fs" : : "a" (GD_UD|3));
		// The kernel does use ES, DS, and SS.  We'll change between
		// the kernel and user data segments as needed.
		asm volatile("movw %%ax,%%es" : : "a" (GD_KD));
		asm volatile("movw %%ax,%%ds" : : "a" (GD_KD));
		asm volatile("movw %%ax,%%ss" : : "a" (GD_KD));
		// Load the kernel text segment into CS.
		asm volatile("ljmp %0,$1f\n 1:\n" : : "i" (GD_KT));
		// For good measure, clear the local descriptor table (LDT),
		// since we don't use it.
		lldt(0);
	}
	popcli();	//enable interrupt

}
//===============================
// 1) CREATE NEW ENV & LOAD IT:
//===============================
// Allocates a new env and loads the named user program into it.
struct Env* env_create(char* user_program_name, unsigned int page_WS_size, unsigned int LRU_second_list_size, unsigned int percent_WS_pages_to_remove)
{
	//[0] 2024: Disable the interrupt through the entire function to avoid concurrency issues while:
	//		1. switching the directories
	//		2. between allocate_environment and removing it later in complete_env..._initi...
	/*THANKS to T58 - 2024/2025*/

	struct Env* e = NULL;
	pushcli();
	{
		//[1] get pointer to the start of the "user_program_name" program in memory
		// Hint: use "get_user_program_info" function,
		// you should set the following "ptr_program_start" by the start address of the user program
		uint8* ptr_program_start = 0;

		struct UserProgramInfo* ptr_user_program_info = get_user_program_info(user_program_name);
		if(ptr_user_program_info == 0)
		{
			popcli();
			return NULL;
		}
		ptr_program_start = ptr_user_program_info->ptr_start ;

		//[2] allocate new environment, (from the free environment list)
		//if there's no one, return NULL
		// Hint: use "allocate_environment" function
		if(allocate_environment(&e) < 0)
		{
			popcli();
			return NULL;
		}

		//[2.5 - 2012] Set program name inside the environment
		//e->prog_name = ptr_user_program_info->name ;
		//2017: changed to fixed size array to be abale to access it from user side
		if (strlen(ptr_user_program_info->name) < PROGNAMELEN)
			strcpy(e->prog_name, ptr_user_program_info->name);
		else
			strncpy(e->prog_name, ptr_user_program_info->name, PROGNAMELEN-1);

		//[3] allocate a frame for the page directory, Don't forget to set the references of the allocated frame.
		//REMEMBER: "allocate_frame" should always return a free frame
		uint32* ptr_user_page_directory;
		unsigned int phys_user_page_directory;
#if USE_KHEAP
		{
			ptr_user_page_directory = create_user_directory();
			phys_user_page_directory = kheap_physical_address((uint32)ptr_user_page_directory);
		}
#endif
		//[4] initialize the new environment by the virtual address of the page directory
		// Hint: use "initialize_environment" function

		//2016
		e->page_WS_max_size = page_WS_size;
		e->page_2nd_WS_size = 0;

		//2020
		if(isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
			e->page_2nd_WS_size = LRU_second_list_size;
		}

		//2018
		if (percent_WS_pages_to_remove == 0)	// If not entered as input, 0 as default value
			e->percentage_of_WS_pages_to_be_removed = DEFAULT_PERCENT_OF_PAGE_WS_TO_REMOVE;
		else
			e->percentage_of_WS_pages_to_be_removed = percent_WS_pages_to_remove;

		initialize_environment(e, ptr_user_page_directory, phys_user_page_directory);

		// We want to load the program into the user virtual space
		// each program is constructed from one or more segments,
		// each segment has the following information grouped in "struct ProgramSegment"
		//	1- uint8 *ptr_start: 	start address of this segment in memory
		//	2- uint32 size_in_file: size occupied by this segment inside the program file,
		//	3- uint32 size_in_memory: actual size required by this segment in memory
		// 	usually size_in_file < or = size_in_memory
		//	4- uint8 *virtual_address: start virtual address that this segment should be copied to it

		//[6] switch to user page directory
		uint32 cur_phys_pgdir = rcr3() ;
		lcr3(e->env_cr3) ;

		//[7] load each program segment into user virtual space
		struct ProgramSegment* seg = NULL;  //use inside PROGRAM_SEGMENT_FOREACH as current segment information
		int segment_counter=0;
		uint32 remaining_ws_pages = (e->page_WS_max_size)-1; // we are reserving 1 page of WS for the stack that will be allocated just before the end of this function
		uint32 lastTableNumber=0xffffffff;

		PROGRAM_SEGMENT_FOREACH(seg, ptr_program_start)
		{
			segment_counter++;
			/// 7.1) allocate space for current program segment and map it at seg->virtual_address then copy its content
			// from seg->ptr_start to seg->virtual_address
			//Hint: use program_segment_alloc_map_copy_workingset()

			//cprintf("SEGMENT #%d, dest start va = %x, dest end va = %x\n",segment_counter, seg->virtual_address, (seg->virtual_address + seg->size_in_memory));
			LOG_STRING("===============================================================================");
			LOG_STATMENT(cprintf("SEGMENT #%d, size_in_file = %d, size_in_memory= %d, dest va = %x",segment_counter,seg->size_in_file,
					seg->size_in_memory, seg->virtual_address));
			LOG_STRING("===============================================================================");

			uint32 allocated_pages=0;
			program_segment_alloc_map_copy_workingset(e, seg, &allocated_pages, remaining_ws_pages, &lastTableNumber);

			remaining_ws_pages -= allocated_pages;
			LOG_STATMENT(cprintf("SEGMENT: allocated pages in WS = %d",allocated_pages));
			LOG_STATMENT(cprintf("SEGMENT: remaining WS pages after allocation = %d",remaining_ws_pages));


			/// 7.2) temporary initialize 1st page in memory then writing it on page file
			uint32 dataSrc_va = (uint32) seg->ptr_start;
			uint32 seg_va = (uint32) seg->virtual_address ;

			uint32 start_first_page = ROUNDDOWN(seg_va , PAGE_SIZE);
			uint32 end_first_page = ROUNDUP(seg_va , PAGE_SIZE);
			uint32 offset_first_page = seg_va  - start_first_page ;

			uint8 *src_ptr =  (uint8*) dataSrc_va;
			uint8 *dst_ptr =  (uint8*) (ptr_temp_page + offset_first_page);
			int i;
			if (offset_first_page)
			{
				memset(ptr_temp_page , 0, PAGE_SIZE);
				for (i = seg_va ; i < end_first_page ; i++, src_ptr++,dst_ptr++ )
				{
					*dst_ptr = *src_ptr ;
				}

				if (pf_add_env_page(e, start_first_page, ptr_temp_page) == E_NO_PAGE_FILE_SPACE)
					panic("ERROR: Page File OUT OF SPACE. can't load the program in Page file!!");

				//LOG_STRING(" -------------------- PAGE FILE: 1st page is written");
			}

			/// 7.3) Start writing the segment ,from 2nd page until before last page, to page file ...

			uint32 start_last_page = ROUNDDOWN(seg_va  + seg->size_in_file, PAGE_SIZE) ;
			uint32 end_last_page = seg_va  + seg->size_in_file;

			for (i = end_first_page ; i < start_last_page ; i+= PAGE_SIZE, src_ptr+= PAGE_SIZE)
			{
				if (pf_add_env_page(e, i, src_ptr) == E_NO_PAGE_FILE_SPACE)
					panic("ERROR: Page File OUT OF SPACE. can't load the program in Page file!!");

			}
			//LOG_STRING(" -------------------- PAGE FILE: 2nd page --> before last page are written");

			/// 7.4) temporary initialize last page in memory then writing it on page file

			dst_ptr =  (uint8*) ptr_temp_page;
			memset(dst_ptr, 0, PAGE_SIZE);

			for (i = start_last_page ; i < end_last_page ; i++, src_ptr++,dst_ptr++ )
			{
				*dst_ptr = *src_ptr;
			}
			if (pf_add_env_page(e, start_last_page, ptr_temp_page) == E_NO_PAGE_FILE_SPACE)
				panic("ERROR: Page File OUT OF SPACE. can't load the program in Page file!!");


			//LOG_STRING(" -------------------- PAGE FILE: last page is written");

			/// 7.5) writing the remaining seg->size_in_memory pages to disk

			uint32 start_remaining_area = ROUNDUP(seg_va + seg->size_in_file,PAGE_SIZE) ;
			uint32 remainingLength = (seg_va + seg->size_in_memory) - start_remaining_area ;

			for (i=0 ; i < ROUNDUP(remainingLength,PAGE_SIZE) ;i+= PAGE_SIZE, start_remaining_area += PAGE_SIZE)
			{
				if (pf_add_empty_env_page(e, start_remaining_area, 1) == E_NO_PAGE_FILE_SPACE)
					panic("ERROR: Page File OUT OF SPACE. can't load the program in Page file!!");
			}
			//LOG_STRING(" -------------------- PAGE FILE: segment remaining area is written (the zeros) ");
		}


		///[8] Clear the modified bit of each page in the pageWorkingSet to indicate it's a clean version
#if USE_KHEAP
		struct WorkingSetElement* wse ;
		LIST_FOREACH(wse, &(e->page_WS_active_list), WorkingSetElement)
		{
			uint32 virtual_address = wse->virtual_address;
			uint32* ptr_page_table;

			//Here, page tables of all working set pages should be exist in memory
			//So, get_page_table should return the existing table
			get_page_table(e->env_page_directory, virtual_address, &ptr_page_table);
			ptr_page_table[PTX(virtual_address)] &= (~PERM_MODIFIED);
		}
#endif

		//[9] now set the entry point of the environment
		set_environment_entry_point(e, ptr_user_program_info->ptr_start);

		//[10] Allocate and map ONE page for the program's initial stack
		// at virtual address USTACKTOP - PAGE_SIZE.
		// we assume that the stack is counted in the environment working set

		e->initNumStackPages = 1;

		//cprintf("\nwill allocate stack pages\n");
		uint32 ptr_user_stack_bottom = (USTACKTOP - 1*PAGE_SIZE);

		uint32 stackVa = USTACKTOP - PAGE_SIZE;
		for(;stackVa >= ptr_user_stack_bottom; stackVa -= PAGE_SIZE)
		{
			//allocate and map
			struct FrameInfo *pp = NULL;
			allocate_frame(&pp);
			loadtime_map_frame(e->env_page_directory, pp, stackVa, PERM_USER | PERM_WRITEABLE);

			//initialize new page by 0's
			memset((void*)stackVa, 0, PAGE_SIZE);

			//now add it to the working set and the page table
			{
#if USE_KHEAP
				wse = env_page_ws_list_create_element(e, (uint32) stackVa);
				LIST_INSERT_TAIL(&(e->page_WS_active_list), wse);
				if (LIST_SIZE(&(e->page_WS_active_list)) == e->page_WS_max_size)
				{
					e->page_last_WS_element = LIST_FIRST(&(e->page_WS_active_list));
				}
				else
				{
					e->page_last_WS_element = NULL;
				}
				//2020
				if(isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
				{
					//Remove wse from page_WS_list
					LIST_REMOVE(&(e->page_WS_active_list), wse);
					//Now: we are sure that at least the top page in the stack will be added to Active list
					//Since we left 1 empty location in the Active list when we loaded the program segments
					uint32 ActiveListSize = e->page_WS_max_size - e->page_2nd_WS_size ;
					if (LIST_SIZE(&(e->page_WS_active_list)) < ActiveListSize)
					{
						LIST_INSERT_HEAD(&(e->page_WS_active_list), wse);
					}
					else
					{
						LIST_INSERT_HEAD(&(e->page_WS_second_list), wse);
					}
				}
#endif
			}

			//add this page to the page file
			int success = pf_add_empty_env_page(e, (uint32)stackVa, 1);
			//if(success == 0) LOG_STATMENT(cprintf("STACK Page added to page file successfully\n"));
		}

		//2020
		//LRU Lists: Reset PRESENT bit of all pages in Second List
		if (isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
			struct WorkingSetElement * elm = NULL;
			LIST_FOREACH(elm, &(e->page_WS_second_list), WorkingSetElement)
			{
				//set it's PRESENT bit to 0
				pt_set_page_permissions(e->env_page_directory, elm->virtual_address, 0, PERM_PRESENT);
			}
		}

		///[11] switch back to the page directory exists before segment loading
		lcr3(cur_phys_pgdir) ;
	}
	//[12] Re-enable the interrupt (if it was too)
	popcli();

	//[13] Copy the prepaged VAs into the corresponding array
#if USE_KHEAP
	e->numOfPrepagedVAs = LIST_SIZE(&(e->page_WS_active_list));
	e->prepagedVAs = kmalloc(sizeof(uint32) * e->numOfPrepagedVAs);
	struct WorkingSetElement *ptrWSE;
	int w = 0;
	LIST_FOREACH(ptrWSE, &(e->page_WS_active_list), WorkingSetElement)
	{
		e->prepagedVAs[w++] = ptrWSE->virtual_address;
	}
	assert(w == e->numOfPrepagedVAs);
#endif

	//[14] Print the initial working set [for debugging]
	{
//		cprintf("Page working set after loading the program...\n");
//		env_page_ws_print(e);

		//	cprintf("Table working set after loading the program...\n");
		//	env_table_ws_print(e);
	}
	return e;
}

//===============================
// 2) START EXECUTING THE PROCESS:
//===============================
// called only at the very first scheduling by scheduler()
// will context_switch() here.  "Return" to user space.
void env_start(void)
{
	static int first = 1;
	// Still holding q.lock from scheduler.
	release_kspinlock(&ProcessQueues.qlock);

	if (first)
	{
		struct Env* p = get_cpu_proc();
		cprintf("\n[ENV_START] %s - %d\n", p->prog_name, p->env_id);

		// Some initialization functions must be run in the context
		// of a regular process (e.g., they call sleep), and thus cannot
		// be run from main().

		//first = 0;
		//cprintf("\n<>CLK OF CPU[%d] WILL BE RESUMED! current timer = %d\n", cpunum(), cpu_last_cnt[cpunum()]);
		//Restart the clock timer for this new process
		cpuclk_restart();
	}
	//Release the big kernel lock before getting into the user code
	unlock_kernel();

	// Return to "caller", actually trapret (see initialize_environment()).
}

//===============================
// 3) FREE ENV FROM THE SYSTEM:
//===============================
// Frees environment "e" and all memory it uses.
//
void env_free(struct Env *e)
{
	if (e != NULL && e->myMailBox != NULL)
		ipc_delete_env_mailbox(e);
	/*REMOVE THIS LINE BEFORE START CODING*/
	//return;
	/**************************************/
	//TODO: [PROJECT'26.BONUS#3] EXIT #1 - [1] env_free
	//TODO: [PROJECT'26.BONUS#4] EXIT #2 - [1] env_free
	{
		//Your code is here
		//Comment the following line
		panic("env_free() is not implemented yet...!!");
	}

	// [*] remove the array of prepaged VAs
	/*(ALREADY DONE for you)*/
	kfree(e->prepagedVAs);

	// [*] remove this program from the page file
	/*(ALREADY DONE for you)*/
	pf_free_env(e); /*(ALREADY DONE for you)*/ // (removes all of the program pages from the page file)
	/*========================*/

	// [*] free the environment (return it back to the free environment list)
	/*(ALREADY DONE for you)*/
	free_environment(e); /*(ALREADY DONE for you)*/ // (frees the environment (returns it back to the free environment list))
	/*========================*/
}

//============================
// 4) PLACE ENV IN EXIT QUEUE:
//============================
//Just add the "curenv" to the EXIT list, then reinvoke the scheduler
void env_exit(void)
{
	struct Env* cur_env = get_cpu_proc();
	assert(cur_env != NULL);
	//context switch in the sched() function which will be called in sched_exit_env()
	sched_exit_env(cur_env->env_id);
}

/***********************************************************************/
//TODO: [PROJECT'26.IM#4] IPC#1 - [0] GIVEN FUNCTIONS
//TODO: [PROJECT'26.IM#5] IPC#2 - [0] GIVEN FUNCTIONS
//===============================
// 6) GET ENV FROM ENV ID:
//===============================
// Converts an envid to an env pointer.
//
// RETURNS
//   0 on success, -E_BAD_ENV on error.
//   On success, sets *penv to the environment.
//   On error, sets *penv to NULL.
//
int envid2env(int32  envid, struct Env **env_store, bool checkperm)
{
	struct Env *e;

	// If envid is zero, return the current environment.
	if (envid == 0) {
		*env_store = get_cpu_proc();
		return 0;
	}

	// Look up the Env structure via the index part of the envid,
	// then check the env_id field in that struct Env
	// to ensure that the envid is not stale
	// (i.e., does not refer to a _previous_ environment
	// that used the same slot in the envs[] array).
	e = &envs[ENVX(envid)];
	if (e->env_status == ENV_FREE || e->env_id != envid) {
		*env_store = 0;
		return E_BAD_ENV;
	}

	// Check that the calling environment has legitimate permission
	// to manipulate the specified environment.
	// If checkperm is set, the specified environment
	// must be either the current environment
	// or an immediate child of the current environment.
	struct Env* cur_env = get_cpu_proc();
	if (checkperm && e != cur_env && e->env_parent_id != cur_env->env_id) {
		*env_store = 0;
		return E_BAD_ENV;
	}

	*env_store = e;
	return 0;
}
/***********************************************************************/

//=================================
// 7) GIVE-UP CPU TO THE SCHEDULER:
//=================================
// Give up the CPU for one scheduling round.
// Ref: xv6-x86 OS
void yield(void)
{
	//cprintf("\n[YIELD] acquire: lock status before acquire = %d\n", qlock.locked);
	acquire_kspinlock(&ProcessQueues.qlock);  //lock: to protect process Qs in multi-CPU
	{
		struct Env* p = get_cpu_proc();
		assert(p != NULL);
		p->env_status = ENV_READY;
		sched();
	}
	release_kspinlock(&ProcessQueues.qlock); ////release lock
	//cprintf("\n[YIELD] release: lock status after release = %d\n", qlock.locked);
}

/******************************************************************************/
//TODO: [PROJECT'26.GM#4] BLOCKING - [0] GIVEN FUNCTIONS
//=================================
// 8) SWITCH TO THE SCHEDULER:
//=================================
// Enter scheduler.  Must hold only the "ProcessQueues.qlock" and have changed proc->state.
// Saves and restores intena because intena is a property of this kernel thread, not this CPU.
// It should be proc->intena and proc->ncli, but that would break in the few places
// where a lock is held but there's no process.
// Ref: xv6-x86 OS
void sched(void)
{
	int intena;
	struct Env *p = get_cpu_proc();
	assert(p != NULL);

	/*To protect process Qs (or info of current process) in multi-CPU*/
	if(!holding_kspinlock(&ProcessQueues.qlock))
		panic("sched: q.lock is not held by this CPU while it's expected to be. ");
	/*Should ensure that the ncli = 1 so that the interrupt will be released after scheduling the next proc*/
	if(mycpu()->ncli != 1)
		panic("sched locks: ncli = %d", mycpu()->ncli);
	if(p->env_status == ENV_RUNNING)
		panic("sched a running process");
	if(read_eflags()&FL_IF)
		panic("sched is interruptible!");
	intena = mycpu()->intena;
	context_switch(&(p->context), mycpu()->scheduler);
	mycpu()->intena = intena;
}
/******************************************************************************/

//===============================
// 9) SWITCH VIRTUAL MEMORYs:
//===============================
// [9.1] Switch h/w page table register to the kernel-only page table,
// for when no process is running.
void switchkvm(void)
{
	lcr3(phys_page_directory);   // switch to the kernel page table
}

// [9.2] Switch TSS and h/w page table to correspond to process p.
void switchuvm(struct Env *proc)
{
	if(proc == 0)
		panic("switchuvm: no process");
	if(proc->kstack == 0)
		panic("switchuvm: no kstack");
	if(proc->env_page_directory == 0)
		panic("switchuvm: no pgdir");

	pushcli();	//disable interrupt - lock: to protect CPU info
	{
		struct CpuInfo* c = mycpu();
		c->proc = proc;

		// Initialize the TSS field of the gdt.
		c->gdt[GD_TSS >> 3] = SEG16(STS_T32A, (uint32) (&(c->ts)), sizeof(struct Taskstate), 0);
		c->gdt[GD_TSS >> 3].sd_s = 0;

		//IN 1-TO-1 SWITCH MODEL: adjust the default stack for the trap to be the user kernel stack
		c->ts.ts_esp0 = (uint32)(c->proc->kstack + KERNEL_STACK_SIZE);
		c->ts.ts_ss0 = GD_KD;
		//cprintf("new TSS esp0 = %x\n", c->ts.ts_esp0);

		// Load the TSS
		ltr(GD_TSS);

		//load the user page directory
		lcr3(c->proc->env_cr3) ;
	}
	popcli();	//enable interrupt
}




//===============================
// ===RUN A GIVEN ENV ON CPU:
//===============================
/*2024: obsolete. Instead, we use context_switch() and User Kernel Stack per process (el7 :))
 * The trapframe already placed in the User Kernel Stack of the corresponding process
 * and thus, the trapret() in trapEntry.S will pop the trapframe & invoke iret
 * */

// Used to run the given environment "e", simply by
// context switch from curenv to env e.
//  (This function does not return.)
//

//extern void sys_unlock_cons();
//extern int interrupt_status ;
//
//void env_run(struct Env *e)
//{
//	if(curenv != e)
//	{
//		curenv = e ;
//		curenv->env_runs++ ;
//
//		switchuvm(e);
//	}
//	curenv->env_status = ENV_RUNNING;
//	//uint16 cnt0 = kclock_read_cnt0();
//	//cprintf("env_run %s [%d]: Cnt BEFORE RESUME = %d\n", curenv->prog_name,curenv->env_id, cnt0);
//	//kclock_start();
//
//	kclock_resume();
//	//cprintf("----------------when resuming = %d\n", curenv->env_tf.tf_eflags & FL_IF);
//
//	/*2023: Instead of stopping the clock at the trap(), just disable the interrupt and
//	 * let the clock count. After resuming the clock, re-enable the interrupt if it was enabled
//	 *
//	*/
////	{
////		if (interrupt_status)
////			sys_unlock_cons();
////	}
//	//cprintf("env_run %s [%d]: Cnt AFTER RESUME = %d\n", curenv->prog_name,curenv->env_id, cnt0);
//	env_pop_tf((curenv->env_tf));
//}


//============================
//===SWITCH TO USER PROGRAM:
//============================
/*2024: obsolete. Instead, we use context_switch() and User Kernel Stack per process (el7 :))
 * The trapframe already placed in the User Kernel Stack of the corresponding process
 * and thus, the trapret() in trapEntry.S will pop the trapframe & invoke iret
 * */

// Restores the register values in the Trapframe with the 'iret' instruction.
// This exits the kernel and starts executing some environment's code.
// This function does not return.
//

//void
//env_pop_tf(struct Trapframe *tf)
//{
//	__asm __volatile("movl %0,%%esp\n"
//			"\tpopal\n"
//			"\tpopl %%es\n"
//			"\tpopl %%ds\n"
//			"\taddl $0x8,%%esp\n" /* skip tf_trapno and tf_errcode */
//			"\tiret"
//			: : "g" (tf) : "memory");
//
//	panic("iret failed");  /* mostly to placate the compiler */
//}

//=================================================================================//
//=============================== END MAIN FUNCTIONS ==============================//
//=================================================================================//


/******************************/
/* HELPER FUNCTIONS */
/******************************/

//======================================
// 2) ALLOCATE NEW ENV STRUCT FROM LIST:
//======================================
// Allocates and initializes a new environment.
// On success, the new environment is stored in *e.
//
// Returns 0 on success, < 0 on failure.  Errors include:
//	E_NO_FREE_ENV if all NENVS environments are allocated
//
int allocate_environment(struct Env** e)
{
	if (!(*e = LIST_FIRST(&env_free_list)))
		return E_NO_FREE_ENV;
	(*e)->env_status = ENV_UNKNOWN;
	return 0;
}

//===============================
// 3) FREE ENV STRUCT:
//===============================
// Free the given environment "e", simply by adding it to the free environment list.
void free_environment(struct Env* e)
{
	if (e != NULL && e->myMailBox != NULL)
		ipc_delete_env_mailbox(e);
	memset(e, 0, sizeof(*e));
	e->env_status = ENV_FREE;
	LIST_INSERT_HEAD(&env_free_list, e);
}

//===============================================
// 4) ALLOCATE & MAP SPACE FOR A PROG SEGMENT:
//===============================================
// Allocate length bytes of physical memory for environment env,
// and map it at virtual address va in the environment's address space.
// Does not zero or otherwise initialize the mapped pages in any way.
// Pages should be writable by user and kernel.
//
// The allocation shouldn't failed
// return 0
//
static int program_segment_alloc_map_copy_workingset(struct Env *e, struct ProgramSegment* seg, uint32* allocated_pages, uint32 remaining_ws_pages, uint32* lastTableNumber)
{
	void *vaddr = seg->virtual_address;
	uint32 length = seg->size_in_memory;

	uint32 end_vaddr = ROUNDUP((uint32)vaddr + length,PAGE_SIZE) ;
	uint32 iVA = ROUNDDOWN((uint32)vaddr,PAGE_SIZE) ;
	int r ;
	uint32 i = 0 ;
	struct FrameInfo *p = NULL;

	*allocated_pages = 0;
	/*2015*/// Load max of 6 pages only for the segment that start with va = 200000 [EXCEPT tpp]
//	if (iVA == 0x200000 && strcmp(e->prog_name, "tpp")!=0)
//		remaining_ws_pages = remaining_ws_pages < 6 ? remaining_ws_pages:6 ;
	/*==========================================================================================*/
	/*2025*/// DON'T Load segment that start with va = 200000 since it's for debugging stab and differ from QMUE to Bochs
	if (iVA == 0x200000)
		remaining_ws_pages = 0 ;
	//In [tpp or tia's]: Load max of 9 pages only for the data segments that start with va = 803000
	if (iVA == 0x803000 && (strcmp(e->prog_name, "tpp")==0 || strcmp(e->prog_name, "tia") ==0
			|| strcmp(e->prog_name, "tia_slave1") == 0 || strcmp(e->prog_name, "tia_slave2") == 0
			|| strcmp(e->prog_name, "tia_slave3") == 0 || strcmp(e->prog_name, "tia_slave4") == 0))
		remaining_ws_pages = remaining_ws_pages < 9 ? remaining_ws_pages:9;
	/*==========================================================================================*/
	for (; iVA < end_vaddr && i<remaining_ws_pages; i++, iVA += PAGE_SIZE)
	{
		// Allocate a page
		allocate_frame(&p) ;

		LOG_STRING("segment page allocated");
		loadtime_map_frame(e->env_page_directory, p, iVA, PERM_USER | PERM_WRITEABLE);
		LOG_STRING("segment page mapped");

#if USE_KHEAP
		struct WorkingSetElement* wse = env_page_ws_list_create_element(e, iVA);
		LIST_INSERT_TAIL(&(e->page_WS_active_list), wse);
#endif
		//2020
		if (isPageReplacmentAlgorithmLRU(PG_REP_LRU_LISTS_APPROX))
		{
#if USE_KHEAP
			//Remove wse from page_WS_list
			LIST_REMOVE(&(e->page_WS_active_list), wse);
			//Always leave 1 page in Active list for the stack
			uint32 ActiveListSize = e->page_WS_max_size - e->page_2nd_WS_size ;
			if (LIST_SIZE(&(e->page_WS_active_list)) < ActiveListSize - 1)
			{
				LIST_INSERT_HEAD(&(e->page_WS_active_list), wse);
			}
			else
			{
				//Add to LRU Second list
				LIST_INSERT_HEAD(&(e->page_WS_second_list), wse);
			}
#endif
		}
		//=======================
#if USE_KHEAP
		if (LIST_SIZE(&(e->page_WS_active_list)) == e->page_WS_max_size)
		{
			e->page_last_WS_element = LIST_FIRST(&(e->page_WS_active_list));
		}
		else
		{
			e->page_last_WS_element = NULL;
		}
#endif
		//if a new table is created during the mapping, add it to the table working set
		if(PDX(iVA) != (*lastTableNumber))
		{
			e->__ptr_tws[e->table_last_WS_index].virtual_address = ROUNDDOWN(iVA, PAGE_SIZE*1024);;
			e->__ptr_tws[e->table_last_WS_index].empty = 0;
			e->__ptr_tws[e->table_last_WS_index].time_stamp = 0x00000000;
			e->table_last_WS_index ++;
			e->table_last_WS_index %= __TWS_MAX_SIZE;
			if (e->table_last_WS_index == 0)
				panic("\nenv_create: Table working set become FULL during the application loading. Please increase the table working set size to be able to load the program successfully\n");
			(*lastTableNumber) = PDX(iVA);
		}

		/// TAKE CARE !!!! this was an destructive error
		/// DON'T MAKE IT " *allocated_pages ++ " EVER !
		(*allocated_pages) ++;
	}
	uint8 *src_ptr = (uint8 *)(seg->ptr_start) ;
	uint8 *dst_ptr = (uint8 *) seg->virtual_address;

	//copy program segment page from (seg->ptr_start) to (seg->virtual_address)

	LOG_STATMENT(cprintf("copying data to allocated area VA %x from source %x",dst_ptr,src_ptr));
	while((uint32)dst_ptr < (ROUNDDOWN((uint32)vaddr,PAGE_SIZE) + (*allocated_pages)*PAGE_SIZE) &&
			((uint32)dst_ptr< ((uint32)vaddr+ seg->size_in_file)) )
	{
		*dst_ptr = *src_ptr ;
		dst_ptr++ ;
		src_ptr++ ;
	}

	LOG_STRING("zeroing remaining page space");
	while((uint32)dst_ptr < (ROUNDDOWN((uint32)vaddr,PAGE_SIZE) + (*allocated_pages)*PAGE_SIZE) )
	{
		*dst_ptr = 0;
		dst_ptr++ ;
	}

	return 0;
}


//==================================================
// 5) DYNAMICALLY ALLOCATE SPACE FOR USER DIRECTORY:
//==================================================
void * create_user_directory()
{
	//[PROJECT PROGRAM LOAD] create_user_directory()
	// Write your code here, remove the panic and write your code
	//panic("create_user_directory() is not implemented yet...!!");

	//Use kmalloc() to allocate a new directory

	//change this "return" according to your answer
	uint32* ptr_user_page_directory = kmalloc(PAGE_SIZE);
	if(ptr_user_page_directory == NULL)
	{
		panic("NOT ENOUGH KERNEL HEAP SPACE");
	}
	return ptr_user_page_directory;
	//return 0;
}

uint32 __cur_k_stk = KERNEL_HEAP_START;
//===========================================================
// 6) ALLOCATE SPACE FOR USER KERNEL STACK (One Per Process):
//===========================================================
void* create_user_kern_stack(uint32* ptr_user_page_directory)
{
#if USE_KHEAP
	//TODO: [PROJECT'26.GM#3] FAULT HANDLER I - [10] create_user_kern_stack
	//Your code is here
	//Comment the following line
	//panic("create_user_kern_stack() is not implemented yet...!!");
	void* userKernStack = kmalloc(KERNEL_STACK_SIZE);
	if (userKernStack == NULL)
		panic("failed to allocate kernel stack");

	//el PDEs etnasakhet abl el call da, fa ay table gdeeda 3mlaha kmalloc lazem ttrbt fel user directory
    for (uint32 stackPageVA = (uint32)userKernStack; stackPageVA < (uint32)userKernStack + KERNEL_STACK_SIZE; stackPageVA += PAGE_SIZE)
	{
		if (ptr_user_page_directory[PDX(stackPageVA)] != ptr_page_directory[PDX(stackPageVA)])
			ptr_user_page_directory[PDX(stackPageVA)] = ptr_page_directory[PDX(stackPageVA)];
	}
	
	pt_set_page_permissions(ptr_user_page_directory, (uint32)userKernStack, 0, PERM_PRESENT);

	return userKernStack;
#else
	panic("kernel heap is off");
	return NULL;
	
	//allocate space for the user kernel stack.
	//remember to leave its bottom page as a GUARD PAGE (i.e. not mapped)
	//return a pointer to the start of the allocated space (including the GUARD PAGE)
#endif
}

//===========================================================
// 6) DELETE USER KERNEL STACK (One Per Process):
//===========================================================
void delete_user_kern_stack(struct Env* e)
{
	//TODO: [PROJECT'26.BONUS#3] EXIT #1 - [2] delete_user_kern_stack
	//TODO: [PROJECT'26.BONUS#4] EXIT #2 - [2] delete_user_kern_stack
	// Write your code here, remove the panic and write your code
	panic("delete_user_kern_stack() is not implemented yet...!!");

	//Delete the allocated space for the user kernel stack of this process "e"
	//remember to delete the bottom GUARD PAGE (i.e. not mapped)
	//NEED TO FIND THE CORRECT PLACE TO CALL IT!
	//(can't call it in env_free() since the stack is already in use during the function)
}

//==============================================================
// 8) INITIALIZE THE ENV [MAIN INIT: DIR, STACK, WS, SHARES...):
//==============================================================
// Initialize the kernel virtual memory layout for environment e.
// 1. set the e->env_pgdir and e->env_cr3 accordingly,
// 2. initialize the kernel portion of the new environment's address space.
// 	  Do NOT (yet) map anything into the user portion of the environment's virtual address space.
// 3. Create user kernel stack for this process and adjust it by
//	  3.1 placing the TrapFrame
//	  3.2 placing the Context switch info
//	  3.3 Setup the context to return to env_start() at the early first run from the scheduler
// 4. Initialize the working set
// 5. Initialize the user dynamic allocator
//
void initialize_environment(struct Env* e, uint32* ptr_user_page_directory, unsigned int phys_user_page_directory)
{
	//panic("initialize_environment function is not completed yet") ;
	// [1] initialize the kernel portion of the new environment's address space.
	// [2] set e->env_pgdir and e->env_cr3 accordingly,
	int i;
	e->env_page_directory = ptr_user_page_directory;
	e->env_cr3 = phys_user_page_directory;

	//copy the kernel area only (to avoid copying the currently shared objects)
	for (i = 0 ; i < PDX(USER_TOP) ; i++)
	{
		e->env_page_directory[i] = 0 ;
	}
	for (i = PDX(USER_TOP) ; i < 1024 ; i++)
	{
		e->env_page_directory[i] = ptr_page_directory[i] ;
	}

	/*2024
	 * Create the User Kernel Stack for this process (to be used for the trap/interrupt)
	 * Place the trap frame at the stack top (will be set during the interrupt/trap)
	 * Place the context below the trap frame
	 * Setup the new context to start executing at the env_start() to do some initializations then
	 * returns to trapret() to pop the trap frame and invoke iret
	 */
	{
		//[1] Create the stack
		e->kstack = create_user_kern_stack(e->env_page_directory);

		//[2] Leave room for the trap frame
		void* sp = e->kstack + KERNEL_STACK_SIZE;
		sp -= sizeof(struct Trapframe);
		e->env_tf = (struct Trapframe *) sp;

		//[3] Set the address of trapret() first - to return on it after env_start() is returned,
		sp -= 4;
		*(uint32*)sp = (uint32)trapret;

		//[4] Place the context next
		sp -= sizeof(struct Context);
		e->context = (struct Context *) sp;

		//[4] Setup the context to return to env_start() at the early first run from the scheduler
		memset(e->context, 0, sizeof(*(e->context)));
		e->context->eip = (uint32) (env_start);

	}

	//IPC: create & initialize mymailbox
	if (ipc_create_env_mailbox(e, MB_MAX_MESSAGES) != 0)
		panic("can't create the local mailbox of this environment %d\n", e->env_id);

	// Initialize the lists and corresponding locks of this env
#if USE_KHEAP == 1
	{
		LIST_INIT(&(e->page_WS_active_list));
		LIST_INIT(&(e->page_WS_second_list));
		LIST_INIT(&(e->referenceStreamList));
		LIST_INIT(&(e->__fmbhl__));
		LIST_INIT(&(e->mailboxHandles.mailbox_handles_list));
		LIST_INIT(&(e->__fshl__));
		LIST_INIT(&(e->shareHandles.share_handles_list));
		for (int sh = 0; sh < SHARE_MAX_HANDLES; ++sh)
		{
			LIST_INSERT_HEAD(&(e->__fshl__), &(e->__shs__[sh]));
		}
		for (int mb = 0; mb < SHARE_MAX_HANDLES; ++mb)
		{
			LIST_INSERT_HEAD(&(e->__fmbhl__), &(e->__mbhs__[mb]));
		}
		init_kspinlock(&(e->shareHandles.handleslock), "sharesHandles lk");
		init_kspinlock(&(e->mailboxHandles.handleslock), "mailboxHandles lk");
	}
#endif

	//initialize environment working set
	for(i=0; i< __TWS_MAX_SIZE; i++)
	{
		e->__ptr_tws[i].virtual_address = 0;
		e->__ptr_tws[i].empty = 1;
		e->__ptr_tws[i].time_stamp = 0 ;
	}

	e->table_last_WS_index = 0;

	e->pageFaultsCounter=0;
	e->tableFaultsCounter=0;

	e->freeingFullWSCounter = 0;
	e->freeingScarceMemCounter = 0;

	e->nModifiedPages=0;
	e->nNotModifiedPages=0;
	e->nClocks = 0;
	e->nSysCalls = 0;
	for (int cp = 0; cp < NCPUS; ++cp) {
		e->nSchedPerCPU[cp] = 0;
	}

	//2020
	e->nPageIn = 0;
	e->nPageOut = 0;
	e->nNewPageAdded = 0;

	//e->shared_free_address = USER_SHARED_MEM_START;

	//Completes other environment initializations, (envID, status and most of registers)
	complete_environment_initialization(e);
}

//========================================================
// 9) COMPLETE INITIALIZATION [OTHERS: ID, REGS, STATUS...):
//========================================================
void complete_environment_initialization(struct Env* e)
{
	//VPT and UVPT map the env's own page table, with
	//different permissions.
	e->env_page_directory[PDX(VPT)]  = e->env_cr3 | PERM_PRESENT | PERM_WRITEABLE;
	e->env_page_directory[PDX(UVPT)] = e->env_cr3 | PERM_PRESENT | PERM_USER;

	// page file directory initialization
	e->disk_env_pgdir= 0;
	e->disk_env_pgdir_PA= 0;
	e->disk_env_tabledir = 0;
	e->disk_env_tabledir_PA = 0;

	int32 generation;
	// Generate an env_id for this environment.
	/*2022: UPDATED*/generation = (e->env_id + (1 << ENVGENSHIFT)) & ~(NEARPOW2NENV - 1);
	if (generation <= 0)	// Don't create a negative env_id.
		generation = 1 << ENVGENSHIFT;
	e->env_id = generation | (e - envs);
	
	if (e->myMailBox != NULL)
		e->myMailBox->ownerID = e->env_id;
	//cprintf("\n[%d] user kernel stack located in [%x,%x)\n", e->env_id, e->kstack, e->kstack + KERNEL_STACK_SIZE);
	//cprintf("ENV_CREATE: envID = %d, orig index in envs = %d, calc index using ENVX = %d\n", e->env_id, (e - envs), ENVX(e->env_id));

	// Set the basic status variables.
	//2017====================================================
	struct Env* cur_env = get_cpu_proc();
	if (cur_env == NULL)
		e->env_parent_id = 0;//no parent;
	else
		e->env_parent_id = cur_env->env_id;//curenv is the parent;
	//========================================================
	e->env_status = ENV_NEW;

	// Clear out all the saved register state,
	// to prevent the register values
	// of a prior environment inhabiting this Env structure
	// from "leaking" into our new environment.
	memset(e->env_tf, 0, sizeof(*(e->env_tf)));

	// Set up appropriate initial values for the segment registers.
	// GD_UD is the user data segment selector in the GDT, and
	// GD_UT is the user text segment selector (see inc/memlayout.h).
	// The low 2 bits of each segment register contains the
	// Requester Privilege Level (RPL); 3 means user mode.

	e->env_tf->tf_ds = GD_UD | 3;
	e->env_tf->tf_es = GD_UD | 3;
	e->env_tf->tf_ss = GD_UD | 3;
	e->env_tf->tf_esp = (uint32*)USTACKTOP;
	e->env_tf->tf_cs = GD_UT | 3;
	// Enable interrupts while in user mode.
	e->env_tf->tf_eflags |= FL_IF;

	// You will set e->env_tf.tf_eip later.


	// commit the allocation
	LIST_REMOVE(&env_free_list ,e);
	return ;
}


//===============================================
// 10) SET EIP REG VALUE BY ENV ENTRY POINT:
//===============================================
void set_environment_entry_point(struct Env* e, uint8* ptr_program_start)
{
	struct Elf * pELFHDR = (struct Elf *)ptr_program_start ;
	if (pELFHDR->e_magic != ELF_MAGIC)
		panic("Matafa2nash 3ala Keda");
	e->env_tf->tf_eip = (uint32*)pELFHDR->e_entry ;
}

//===============================================
// 13) SEG NEXT [TO BE USED IN PROG_SEG_FOREACH]:
//===============================================
struct ProgramSegment* PROGRAM_SEGMENT_NEXT(struct ProgramSegment* seg, uint8* ptr_program_start)
{
	int index = (*seg).segment_id++;

	struct Proghdr *ph, *eph;
	struct Elf * pELFHDR = (struct Elf *)ptr_program_start ;
	if (pELFHDR->e_magic != ELF_MAGIC)
		panic("Matafa2nash 3ala Keda");
	ph = (struct Proghdr *) ( ((uint8 *) ptr_program_start) + pELFHDR->e_phoff);

	while (ph[(*seg).segment_id].p_type != ELF_PROG_LOAD && ((*seg).segment_id < pELFHDR->e_phnum)) (*seg).segment_id++;
	index = (*seg).segment_id;

	if(index < pELFHDR->e_phnum)
	{
		(*seg).ptr_start = (uint8 *) ptr_program_start + ph[index].p_offset;
		(*seg).size_in_memory =  ph[index].p_memsz;
		(*seg).size_in_file = ph[index].p_filesz;
		(*seg).virtual_address = (uint8*)ph[index].p_va;
		return seg;
	}
	return 0;
}

//===============================================
// 14) SEG FIRST [TO BE USED IN PROG_SEG_FOREACH]:
//===============================================
struct ProgramSegment PROGRAM_SEGMENT_FIRST( uint8* ptr_program_start)
{
	struct ProgramSegment seg;
	seg.segment_id = 0;

	struct Proghdr *ph, *eph;
	struct Elf * pELFHDR = (struct Elf *)ptr_program_start ;
	if (pELFHDR->e_magic != ELF_MAGIC)
		panic("Matafa2nash 3ala Keda");
	ph = (struct Proghdr *) ( ((uint8 *) ptr_program_start) + pELFHDR->e_phoff);
	while (ph[(seg).segment_id].p_type != ELF_PROG_LOAD && ((seg).segment_id < pELFHDR->e_phnum)) (seg).segment_id++;
	int index = (seg).segment_id;

	if(index < pELFHDR->e_phnum)
	{
		(seg).ptr_start = (uint8 *) ptr_program_start + ph[index].p_offset;
		(seg).size_in_memory =  ph[index].p_memsz;
		(seg).size_in_file = ph[index].p_filesz;
		(seg).virtual_address = (uint8*)ph[index].p_va;
		return seg;
	}
	seg.segment_id = -1;
	return seg;
}



//===============================================================================
// 15) CLEANUP MODIFIED BUFFER [TO BE USED AS LAST STEP WHEN ADD ENV TO EXIT Q]:
//===============================================================================
void cleanup_buffers(struct Env* e)
{
	panic("Not implemented");
}


