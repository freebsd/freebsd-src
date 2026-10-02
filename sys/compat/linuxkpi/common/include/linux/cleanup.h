/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2024-2026 The FreeBSD Foundation
 *
 * This software was developed by Björn Zeeb under sponsorship from
 * the FreeBSD Foundation.
 */

#ifndef	_LINUXKPI_LINUX_CLEANUP_H
#define	_LINUXKPI_LINUX_CLEANUP_H

#include <linux/err.h>
#include <linux/compiler.h>

#define	LKPI_CLASS_NAME(_name, _s)					\
    __CONCAT(__CONCAT(class_, _name), _s)

#define	__cleanup(_f)		__attribute__((__cleanup__(_f)))

/*
 * On Linux, the following macro is called `DEFINE_CLASS()`. However it
 * conflicts with FreeBSD's macro defined in <sys/kobj.h>.
 *
 * Note: "_T" are special as they are exposed into common code for
 * statements.  Extra care should be taken when changing the code.
 */
#define	LINUXKPI_DEFINE_CLASS(_name, _type, _exit, _init, _init_args...)\
    typedef _type LKPI_CLASS_NAME(_name, _t);				\
									\
    static inline _type							\
    LKPI_CLASS_NAME(_name, _constructor)(_init_args)			\
    {									\
	_type v = _init;						\
	return (v);							\
    }									\
									\
    static inline void							\
    LKPI_CLASS_NAME(_name, _destructor)(_type *p)			\
    {									\
	_type _T = *p;							\
	_exit;								\
    }

#define	CLASS(_name, _var)						\
    LKPI_CLASS_NAME(_name, _t) _var					\
	__cleanup(LKPI_CLASS_NAME(_name, _destructor)) =		\
	LKPI_CLASS_NAME(_name, _constructor)

/*
 * Note: "_T" are special as they are exposed into common code for
 * statements.  Extra care should be taken when changing the code.
 */
#define	DEFINE_GUARD(_name, _type, _lock, _unlock)			\
    LINUXKPI_DEFINE_CLASS(_name, _type, _unlock, ({ _lock; _T; }), _type _T)

/* We need to keep these calls unique. */
#define	guard(_name)							\
    CLASS(_name, __UNIQUE_ID(guard))

#define	DEFINE_FREE(_name, _type, _f)					\
    static inline void							\
    __free_ ## _name(void *p)						\
    {									\
	_type _T;							\
									\
	_T = *(_type *)p;						\
	_f;								\
    }

#define	__free(_name)		__cleanup(__free_##_name)

/*
 * Our initial version go broken up.  Some simplifications like using
 * "bool" for the lock had to be changed to a more general type.
 * _T is still special and, like other bits, may not always be used,
 * so tag with __unused (or better the LinuxKPI __maybe_unused).
 */
#define	_DEFINE_LOCK_GUARD_0(_name, _lock)				\
    static inline LKPI_CLASS_NAME(_name, _t)				\
    LKPI_CLASS_NAME(_name, _constructor)(void)				\
    {									\
	LKPI_CLASS_NAME(_name, _t) _tmp;				\
	LKPI_CLASS_NAME(_name, _t) *_T __maybe_unused;			\
									\
	_tmp.lock = (void *)1;						\
	_T = &_tmp;							\
	_lock;								\
	return (_tmp);							\
    }

#define	_DEFINE_LOCK_GUARD_1(_name, _type, _lock)			\
    static inline LKPI_CLASS_NAME(_name, _t)				\
    LKPI_CLASS_NAME(_name, _constructor)(_type *l)			\
    {									\
	LKPI_CLASS_NAME(_name, _t) _tmp;				\
	LKPI_CLASS_NAME(_name, _t) *_T __maybe_unused;			\
									\
	_tmp.lock = l;							\
	_T = &_tmp;							\
	_lock;								\
	return (_tmp);							\
    }

#define	_GUARD_IS_ERR(_v)						\
    ({									\
	uintptr_t x = (uintptr_t)(void *)(_v);				\
	IS_ERR_VALUE(x);						\
    })

#define	__is_cond_ptr(_name)						\
    LKPI_CLASS_NAME(_name, _is_cond)
#define	__guard_ptr(_name)						\
    LKPI_CLASS_NAME(_name, _ptr)

#define	_DEFINE_CLEANUP_IS_CONDITIONAL(_name, _b)			\
    static const bool LKPI_CLASS_NAME(_name, _is_cond) __maybe_unused = _b

#define	_DEFINE_GUARD_LOCK_PTR(_name, _lp)				\
    static inline void *						\
    LKPI_CLASS_NAME(_name, _lock_ptr)(LKPI_CLASS_NAME(_name, _t) *_T)	\
    {									\
	void *_p;							\
									\
	_p = (void *)(uintptr_t)*(_lp);					\
	if (IS_ERR(_p))							\
		_p = NULL;						\
	return (_p);							\
    }

#define	_DEFINE_UNLOCK_GUARD(_name, _type, _unlock, ...)		\
    typedef struct {							\
	_type *lock;							\
	__VA_ARGS__;							\
    } LKPI_CLASS_NAME(_name, _t);	    				\
									\
    static inline void							\
    LKPI_CLASS_NAME(_name, _destructor)(LKPI_CLASS_NAME(_name, _t) *_T)	\
    {									\
	if (!_GUARD_IS_ERR(_T->lock)) {					\
	    _unlock;							\
	}								\
    }									\
									\
    _DEFINE_GUARD_LOCK_PTR(_name, &_T->lock)

#define	DEFINE_LOCK_GUARD_0(_name, _lock, _unlock, ...)			\
    _DEFINE_CLEANUP_IS_CONDITIONAL(_name, false);			\
    _DEFINE_UNLOCK_GUARD(_name, void, _unlock, __VA_ARGS__)		\
    _DEFINE_LOCK_GUARD_0(_name, _lock)

/* This allows the type to be set. */
#define	DEFINE_LOCK_GUARD_1(_name, _type, _lock, _unlock, ...)		\
    _DEFINE_CLEANUP_IS_CONDITIONAL(_name, false);			\
    _DEFINE_UNLOCK_GUARD(_name, _type, _unlock, __VA_ARGS__)		\
    _DEFINE_LOCK_GUARD_1(_name, _type, _lock)

#define	_scoped_guard(_name, _l, ...)					\
    for (CLASS(_name, _scoped)(__VA_ARGS__);				\
	1 /*__guard_ptr(_name)(&_scoped) || !__is_cond_ptr(_name) */;	\
	({ goto _l; }))							\
		if (0) {						\
_l:									\
			break;						\
		} else

#define	scoped_guard(_name, ...)					\
    _scoped_guard(_name, __UNIQUE_ID(label), ##__VA_ARGS__)

#endif	/* _LINUXKPI_LINUX_CLEANUP_H */
