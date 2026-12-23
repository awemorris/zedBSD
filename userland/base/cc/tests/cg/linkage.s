	.text
	.globl g_func
	.type g_func, @function
	.p2align 4
g_func:
	.size g_func, .-g_func
	.text
	.weak w_func
	.type w_func, @function
	.p2align 4
w_func:
	.size w_func, .-w_func
	.bss
	.globl h_obj
	.hidden h_obj
	.type h_obj, @object
	.p2align 2
h_obj:
	.zero 4
	.size h_obj, 4
	.bss
	.globl p_obj
	.protected p_obj
	.type p_obj, @object
	.p2align 2
p_obj:
	.zero 4
	.size p_obj, 4
	.bss
	.globl i_obj
	.internal i_obj
	.type i_obj, @object
	.p2align 2
i_obj:
	.zero 4
	.size i_obj, 4
	.bss
	.type l_obj, @object
	.p2align 2
l_obj:
	.zero 4
	.size l_obj, 4
	.bss
	.weak w_obj
	.type w_obj, @object
	.p2align 2
w_obj:
	.zero 4
	.size w_obj, 4
	.bss
	.weak wh_obj
	.hidden wh_obj
	.type wh_obj, @object
	.p2align 2
wh_obj:
	.zero 4
	.size wh_obj, 4
	.weak ext_weak
	.hidden ext_hidden
	.weak ext_protected
	.protected ext_protected
