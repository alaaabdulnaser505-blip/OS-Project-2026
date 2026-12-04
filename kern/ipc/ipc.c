/*
 * ipc.c
 *
 *  Created on: Sep 28, 2026
 *      Author: HP
 */
#include <kern/ipc/ipc.h>
#include <kern/mem/kheap.h>
#include <kern/proc/user_environment.h>
#include <kern/cpu/cpu.h>
#include <inc/error.h>

//==================================================================================//
//============================== GIVEN FUNCTIONS ===================================//
//==================================================================================//
/******************************************************************************/
//TODO: [PROJECT'26.IM#5] IPC#2 - [0] GIVEN FUNCTIONS
//=============================
// [1] Allocate MailboxHandle:
//=============================
//Allocate MailboxHandle object from the local storage of the given env
//Return:
//	a) if found: new MailboxHandle object
//	b) else: NULL
struct MailboxHandle* allocate_mailbox_handle(struct Env* e)
{
	struct MailboxHandle* handle = LIST_FIRST(&(e->__fmbhl__));
	if (handle == NULL) return NULL;
	LIST_REMOVE(&(e->__fmbhl__), handle);
	return handle;
}
//===========================
// [2] Free MailboxHandle:
//===========================
//Free MailboxHandle object by adding it to the local storage of the given env
void free_mailbox_handle(struct Env* e, struct MailboxHandle* mailboxHandle)
{
	if (mailboxHandle == NULL) return ;
	memset(mailboxHandle, 0, sizeof(struct MailboxHandle));
	LIST_INSERT_HEAD(&(e->__fmbhl__), mailboxHandle);
}
/******************************************************************************/

//=====================================================================================//
//============================== REQUIRED FUNCTIONS ===================================//
//=====================================================================================//
static void end_mailbox_op(struct Mailbox *mb)
{
	mb->activeOps--;
	int freeIt = (!mb->isValid && mb->activeOps == 0);
	release_kspinlock(&mb->lk);
	if (freeIt)
		kfree(mb);
}
/**********************/
/*Kernel IPC Functions*/
/**********************/
int ipc_create_env_mailbox(struct Env *e, uint32 mailboxSize)
{
	//TODO: [PROJECT'26.IM#4] IPC#1 - [2] ipc_create_env_mailbox
	//Your code is here

	struct Mailbox *mb = kmalloc(sizeof(struct Mailbox));
	if (mb == NULL)
		return E_NO_MEM;

	memset(mb, 0, sizeof(struct Mailbox));
	mb->ownerID = e->env_id;
	strncpy(mb->name, e->prog_name, NAMELEN - 1);
	LIST_INIT(&mb->messages);
	mb->msgsMaxCnt = mailboxSize;
	init_channel(&mb->blockedSenders, "mailbox senders");
	init_channel(&mb->blockedReceivers, "mailbox receivers");
	init_kspinlock(&mb->lk, "mailbox lock");
	mb->isValid = 1;

	e->myMailBox = mb;
	return 0;
	
	//Comment the following line
	//warn("Not Implemented Yet!");

	//Note: this function already called in initialize_environment(...)
}
int ipc_delete_env_mailbox(struct Env *e)
{
	//TODO: [PROJECT'26.IM#4] IPC#1 - [3] ipc_delete_env_mailbox
	//Your code is here

	struct Mailbox *mb = e->myMailBox;
	if (mb == NULL)
		return 0;

	acquire_kspinlock(&mb->lk);
	mb->isValid = 0;
	e->myMailBox = NULL;

	//1. Destroy all messages in the queue
	struct Message *msg;
	while ((msg = LIST_FIRST(&mb->messages)) != NULL)
	{
		LIST_REMOVE(&mb->messages, msg);
		kfree(msg);
	}
	mb->msgsCnt = 0;

	//2. Send MSG_SEND_INV_MB to every blocked sender (in its own local mailbox)
	for (struct Env *sender = LIST_FIRST(&mb->blockedSenders.queue); sender != NULL; sender = LIST_NEXT(sender))
	{
		struct Mailbox *senderMB = sender->myMailBox;
		struct Message *note = kmalloc(sizeof(struct Message));
		if (note == NULL)
			continue;
		if (senderMB == NULL || senderMB == mb)
		{
			kfree(note);
			continue;
		}
		memset(note, 0, sizeof(struct Message));
		note->senderID = mb->ownerID;
		note->receiverID = sender->env_id;
		note->type = MSG_SEND_INV_MB;

		acquire_kspinlock(&senderMB->lk);
		LIST_INSERT_TAIL(&senderMB->messages, note);
		senderMB->msgsCnt++;
		wakeup_one(&senderMB->blockedReceivers);
		release_kspinlock(&senderMB->lk);
	}

	//3. Awaken all blocked senders (and receivers, if the env is killed while receiving)
	wakeup_all(&mb->blockedSenders);
	wakeup_all(&mb->blockedReceivers);

	//4. Reset the members
	mb->name[0] = '\0';
	mb->ownerID = 0;
	mb->msgsMaxCnt = 0;

	//5. Delete the object (if a woken-up syscall still uses it, it will free it when it finishes)
	int freeIt = (mb->activeOps == 0);
	release_kspinlock(&mb->lk);
	if (freeIt)
		kfree(mb);
	return 0;
	
	//Comment the following line
	//panic("ipc_delete_env_mailbox() is not implemented yet...!!");
}
int ipc_get_mailbox(uint32 mailboxHandle, struct Mailbox *mb)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [5] ipc_get_mailbox
	//Your code is here
	//Comment the following line
	panic("ipc_get_mailbox() is not implemented yet...!!");

	/* Get mailbox object using the info from the given handle
	 * "mb" is a return param (passed by reference)
	 */
}

/*************************/
/*Kernel IPC System Calls*/
/*************************/
int sys_ipc_send(uint32 destMailboxHandle, struct Message *msg)
{
	//TODO: [PROJECT'26.IM#4] IPC#1 - [5] sys_ipc_send
	//Your code is here

	struct Env *cur = get_cpu_proc();
	struct Mailbox *mb;

	if (msg->senderID != cur->env_id)
		return E_MB_OPER_FAILED;
	if (msg->type == MSG_DATA && (msg->length == 0 || msg->length > MSG_MAX_SIZE))
		return E_MB_OPER_FAILED;

	//1. Get the mailbox
	if (destMailboxHandle == 0)
	{
		struct Env *dest = NULL;
		if (envid2env(msg->receiverID, &dest, 0) < 0 || dest->myMailBox == NULL)
			return E_MB_NOT_EXIST;
		mb = dest->myMailBox;
	}
	else
	{
		int ret = ipc_get_mailbox(destMailboxHandle, &mb, MB_SENDER);
		if (ret < 0)
			return ret;
	}

	//Copy the message to the kernel (before blocking)
	struct Message *kmsg = kmalloc(sizeof(struct Message));
	if (kmsg == NULL)
		return E_NO_MEM;
	memset(kmsg, 0, sizeof(struct Message));
	kmsg->senderID = msg->senderID;
	kmsg->receiverID = msg->receiverID;
	kmsg->type = msg->type;
	if (msg->type == MSG_DATA)
	{
		kmsg->length = msg->length;
		memcpy(kmsg->data, msg->data, msg->length);
	}

	acquire_kspinlock(&mb->lk);
	mb->activeOps++;

	//2. If the mailbox is full, block on "senders" channel
	while (mb->isValid && mb->msgsCnt >= mb->msgsMaxCnt)
		sleep(&mb->blockedSenders, &mb->lk);

	//3. Enqueue the message & wake-up a blocked receiver
	if (mb->isValid)
	{
		LIST_INSERT_TAIL(&mb->messages, kmsg);
		mb->msgsCnt++;
		wakeup_one(&mb->blockedReceivers);
	}
	else
	{
		//The mailbox was deleted while we were blocked: the sender is notified by MSG_SEND_INV_MB
		//(don't return an error, the user function would panic)
		kfree(kmsg);
	}
	end_mailbox_op(mb);
	return 0;
	
	//Comment the following line
	//panic("sys_ipc_send() is not implemented yet...!!");

}
int sys_ipc_receive(uint32 srcMailboxHandle, struct Message *msg)
{
	//TODO: [PROJECT'26.IM#4] IPC#1 - [7] sys_ipc_receive
	//Your code is here

	struct Env *cur = get_cpu_proc();
	struct Mailbox *mb;

	if (msg->receiverID != cur->env_id && msg->receiverID != UINT_MAX)
		return E_MB_OPER_FAILED;

	//1. Get the mailbox
	if (srcMailboxHandle == 0)
	{
		mb = cur->myMailBox;
		if (mb == NULL)
			return E_MB_NOT_EXIST;
	}
	else
	{
		int ret = ipc_get_mailbox(srcMailboxHandle, &mb, MB_RECEIVER);
		if (ret < 0)
			return ret;
	}

	acquire_kspinlock(&mb->lk);
	mb->activeOps++;

	//2. If the mailbox is empty, block on "receivers" channel
	while (mb->isValid && mb->msgsCnt == 0)
		sleep(&mb->blockedReceivers, &mb->lk);

	if (!mb->isValid)
	{
		end_mailbox_op(mb);
		return E_MB_NOT_EXIST;
	}

	//3. Dequeue a message & wake-up blocked sender(s) (ALL of them if it was the last message)
	struct Message *kmsg = LIST_FIRST(&mb->messages);
	LIST_REMOVE(&mb->messages, kmsg);
	mb->msgsCnt--;
	if (mb->msgsCnt == 0)
		wakeup_all(&mb->blockedSenders);
	else
		wakeup_one(&mb->blockedSenders);

	struct Message received = *kmsg;
	kfree(kmsg);
	end_mailbox_op(mb);

	//4. Copy the message to the user (without the list pointers)
	msg->senderID = received.senderID;
	msg->receiverID = received.receiverID;
	msg->type = received.type;
	msg->length = received.length;
	if (received.type == MSG_DATA)
		memcpy(msg->data, received.data, received.length);
	return 0;
	
	//Comment the following line
	//panic("sys_ipc_receive() is not implemented yet...!!");

}
int sys_ipc_create_mailbox(char *mailboxName)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [1] sys_ipc_create_mailbox
	//Your code is here
	//Comment the following line
	panic("sys_ipc_create_mailbox() is not implemented yet...!!");
}

int sys_ipc_delete_mailbox(uint32 mailboxHandle)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [2] sys_ipc_delete_mailbox
	//Your code is here
	//Comment the following line
	panic("sys_ipc_delete_mailbox() is not implemented yet...!!");
}

int sys_ipc_connect(uint32 ownerID, char *mailboxName, uint8 connectType)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [3] sys_ipc_connect
	//Your code is here
	//Comment the following line
	panic("sys_ipc_connect() is not implemented yet...!!");
}

int sys_ipc_disconnect(uint32 mailboxHandle)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [4] sys_ipc_disconnect
	//Your code is here
	//Comment the following line
	panic("sys_ipc_disconnect() is not implemented yet...!!");
}

int sys_ipc_broadcast(uint32 destMailboxHandle, struct Message *msg)
{
	//TODO: [PROJECT'26.IM#5] IPC#2 - [7] sys_ipc_broadcast
	//Your code is here
	//Comment the following line
	panic("sys_ipc_broadcast() is not implemented yet...!!");
}
