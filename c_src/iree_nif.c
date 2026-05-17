// iree_nif.c — minimal Erlang NIF wrapping IREE's runtime API.
//
// Exposes:
//   load_module(driver, vmfb_bytes)  -> {:ok, handle} | {:error, reason}
//   call(handle, fn_name, [{shape, type, bytes}, ...]) -> {:ok, bytes} | {:error, reason}
//   release_module(handle)           -> :ok
//
// "Handle" is an ErlNifResource wrapping the IREE instance + device +
// session + call objects. One module-load creates one handle; the
// caller can invoke it many times.

#include <erl_nif.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iree/runtime/api.h"
#include "iree/base/allocator.h"
#include "iree/base/api.h"
#include "iree/hal/api.h"

// ── Resource type ─────────────────────────────────────────────────────────

typedef struct {
    iree_runtime_instance_t* instance;
    iree_hal_device_t*       device;
    iree_runtime_session_t*  session;
} iree_module_t;

static ErlNifResourceType* RES_TYPE = NULL;

static void module_dtor(ErlNifEnv* env, void* obj) {
    (void)env;
    iree_module_t* m = (iree_module_t*)obj;
    if (m->session) iree_runtime_session_release(m->session);
    if (m->device)  iree_hal_device_release(m->device);
    if (m->instance) iree_runtime_instance_release(m->instance);
    memset(m, 0, sizeof(*m));
}

// ── Helpers ───────────────────────────────────────────────────────────────

static ERL_NIF_TERM mk_error_str(ErlNifEnv* env, const char* what, iree_status_t st) {
    char buf[512];
    iree_host_size_t actual = 0;
    iree_status_format(st, sizeof(buf) - 1, buf, &actual);
    buf[actual < sizeof(buf) ? actual : sizeof(buf) - 1] = '\0';
    iree_status_ignore(st);

    ErlNifBinary bin;
    size_t prefix = strlen(what);
    enif_alloc_binary(prefix + 2 + actual, &bin);
    memcpy(bin.data, what, prefix);
    memcpy(bin.data + prefix, ": ", 2);
    memcpy(bin.data + prefix + 2, buf, actual);
    return enif_make_tuple2(
        env,
        enif_make_atom(env, "error"),
        enif_make_binary(env, &bin));
}

static int copy_binary_atom(ErlNifEnv* env, ERL_NIF_TERM term, char* out, size_t out_sz) {
    ErlNifBinary bin;
    if (enif_inspect_iolist_as_binary(env, term, &bin) || enif_inspect_binary(env, term, &bin)) {
        size_t n = bin.size < out_sz - 1 ? bin.size : out_sz - 1;
        memcpy(out, bin.data, n);
        out[n] = '\0';
        return 1;
    }
    if (enif_get_atom(env, term, out, (unsigned)out_sz, ERL_NIF_LATIN1)) {
        return 1;
    }
    return 0;
}

// ── load_module(driver, vmfb_bytes) ───────────────────────────────────────

static ERL_NIF_TERM nif_load_module(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
    (void)argc;
    char driver[64];
    ErlNifBinary vmfb;

    if (!copy_binary_atom(env, argv[0], driver, sizeof(driver))) {
        return enif_make_badarg(env);
    }
    if (!enif_inspect_binary(env, argv[1], &vmfb)) {
        return enif_make_badarg(env);
    }

    iree_module_t* m = enif_alloc_resource(RES_TYPE, sizeof(iree_module_t));
    memset(m, 0, sizeof(*m));

    // Instance with all available drivers compiled in.
    iree_runtime_instance_options_t opts;
    iree_runtime_instance_options_initialize(&opts);
    iree_runtime_instance_options_use_all_available_drivers(&opts);

    iree_status_t st = iree_runtime_instance_create(
        &opts, iree_allocator_system(), &m->instance);
    if (!iree_status_is_ok(st)) {
        enif_release_resource(m);
        return mk_error_str(env, "instance_create", st);
    }

    st = iree_runtime_instance_try_create_default_device(
        m->instance,
        iree_make_cstring_view(driver),
        &m->device);
    if (!iree_status_is_ok(st)) {
        enif_release_resource(m);
        return mk_error_str(env, "create_default_device", st);
    }

    iree_runtime_session_options_t sopts;
    iree_runtime_session_options_initialize(&sopts);
    st = iree_runtime_session_create_with_device(
        m->instance, &sopts, m->device,
        iree_runtime_instance_host_allocator(m->instance),
        &m->session);
    if (!iree_status_is_ok(st)) {
        enif_release_resource(m);
        return mk_error_str(env, "session_create", st);
    }

    st = iree_runtime_session_append_bytecode_module_from_memory(
        m->session,
        iree_make_const_byte_span(vmfb.data, vmfb.size),
        iree_allocator_null());
    if (!iree_status_is_ok(st)) {
        enif_release_resource(m);
        return mk_error_str(env, "append_module", st);
    }

    ERL_NIF_TERM handle = enif_make_resource(env, m);
    enif_release_resource(m);
    return enif_make_tuple2(env, enif_make_atom(env, "ok"), handle);
}

// ── call(handle, fn_name, [{shape, type, bytes}, ...]) ────────────────────

static iree_hal_element_type_t parse_type_atom(const char* s) {
    if (strcmp(s, "f32") == 0) return IREE_HAL_ELEMENT_TYPE_FLOAT_32;
    if (strcmp(s, "f16") == 0) return IREE_HAL_ELEMENT_TYPE_FLOAT_16;
    if (strcmp(s, "s32") == 0) return IREE_HAL_ELEMENT_TYPE_SINT_32;
    if (strcmp(s, "u32") == 0) return IREE_HAL_ELEMENT_TYPE_UINT_32;
    if (strcmp(s, "s8")  == 0) return IREE_HAL_ELEMENT_TYPE_SINT_8;
    if (strcmp(s, "u8")  == 0) return IREE_HAL_ELEMENT_TYPE_UINT_8;
    return IREE_HAL_ELEMENT_TYPE_NONE;
}

static ERL_NIF_TERM nif_call(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
    (void)argc;
    iree_module_t* m;
    if (!enif_get_resource(env, argv[0], RES_TYPE, (void**)&m)) {
        return enif_make_badarg(env);
    }
    char fn_name[256];
    if (!copy_binary_atom(env, argv[1], fn_name, sizeof(fn_name))) {
        return enif_make_badarg(env);
    }

    iree_runtime_call_t call;
    iree_status_t st = iree_runtime_call_initialize_by_name(
        m->session, iree_make_cstring_view(fn_name), &call);
    if (!iree_status_is_ok(st)) {
        return mk_error_str(env, "call_init", st);
    }

    iree_hal_allocator_t* hal_alloc = iree_hal_device_allocator(m->device);

    // Walk the input list.
    unsigned in_len = 0;
    if (!enif_get_list_length(env, argv[2], &in_len)) {
        iree_runtime_call_deinitialize(&call);
        return enif_make_badarg(env);
    }

    ERL_NIF_TERM head, tail = argv[2];
    for (unsigned i = 0; i < in_len; i++) {
        if (!enif_get_list_cell(env, tail, &head, &tail)) {
            iree_runtime_call_deinitialize(&call);
            return enif_make_badarg(env);
        }
        const ERL_NIF_TERM* tup;
        int arity;
        if (!enif_get_tuple(env, head, &arity, &tup) || arity != 3) {
            iree_runtime_call_deinitialize(&call);
            return enif_make_badarg(env);
        }

        // shape: list of ints
        unsigned rank = 0;
        if (!enif_get_list_length(env, tup[0], &rank) || rank > 8) {
            iree_runtime_call_deinitialize(&call);
            return enif_make_badarg(env);
        }
        iree_hal_dim_t shape[8];
        ERL_NIF_TERM sh, sht = tup[0];
        for (unsigned d = 0; d < rank; d++) {
            int v;
            if (!enif_get_list_cell(env, sht, &sh, &sht) || !enif_get_int(env, sh, &v)) {
                iree_runtime_call_deinitialize(&call);
                return enif_make_badarg(env);
            }
            shape[d] = (iree_hal_dim_t)v;
        }

        // type atom
        char type_str[16];
        if (!copy_binary_atom(env, tup[1], type_str, sizeof(type_str))) {
            iree_runtime_call_deinitialize(&call);
            return enif_make_badarg(env);
        }
        iree_hal_element_type_t etype = parse_type_atom(type_str);
        if (etype == IREE_HAL_ELEMENT_TYPE_NONE) {
            iree_runtime_call_deinitialize(&call);
            return enif_make_badarg(env);
        }

        // bytes
        ErlNifBinary bytes;
        if (!enif_inspect_binary(env, tup[2], &bytes)) {
            iree_runtime_call_deinitialize(&call);
            return enif_make_badarg(env);
        }

        iree_hal_buffer_params_t bparams = {
            .type  = IREE_HAL_MEMORY_TYPE_DEVICE_LOCAL,
            .usage = IREE_HAL_BUFFER_USAGE_DEFAULT,
        };
        iree_hal_buffer_view_t* view = NULL;
        st = iree_hal_buffer_view_allocate_buffer_copy(
            m->device, hal_alloc, rank, shape, etype,
            IREE_HAL_ENCODING_TYPE_DENSE_ROW_MAJOR, bparams,
            iree_make_const_byte_span(bytes.data, bytes.size), &view);
        if (!iree_status_is_ok(st)) {
            iree_runtime_call_deinitialize(&call);
            return mk_error_str(env, "input_alloc", st);
        }
        st = iree_runtime_call_inputs_push_back_buffer_view(&call, view);
        iree_hal_buffer_view_release(view);
        if (!iree_status_is_ok(st)) {
            iree_runtime_call_deinitialize(&call);
            return mk_error_str(env, "input_push", st);
        }
    }

    st = iree_runtime_call_invoke(&call, 0);
    if (!iree_status_is_ok(st)) {
        iree_runtime_call_deinitialize(&call);
        return mk_error_str(env, "invoke", st);
    }

    // Pull one output buffer view, copy to BEAM binary.
    iree_hal_buffer_view_t* out_view = NULL;
    st = iree_runtime_call_outputs_pop_front_buffer_view(&call, &out_view);
    if (!iree_status_is_ok(st)) {
        iree_runtime_call_deinitialize(&call);
        return mk_error_str(env, "output_pop", st);
    }

    iree_hal_buffer_t* out_buf = iree_hal_buffer_view_buffer(out_view);
    iree_device_size_t out_sz = iree_hal_buffer_byte_length(out_buf);

    ErlNifBinary out_bin;
    enif_alloc_binary((size_t)out_sz, &out_bin);

    st = iree_hal_device_transfer_d2h(
        m->device, out_buf, 0, out_bin.data, out_sz,
        IREE_HAL_TRANSFER_BUFFER_FLAG_DEFAULT,
        iree_infinite_timeout());

    iree_hal_buffer_view_release(out_view);
    iree_runtime_call_deinitialize(&call);

    if (!iree_status_is_ok(st)) {
        enif_release_binary(&out_bin);
        return mk_error_str(env, "d2h", st);
    }

    return enif_make_tuple2(
        env,
        enif_make_atom(env, "ok"),
        enif_make_binary(env, &out_bin));
}

// ── release_module(handle) ────────────────────────────────────────────────

static ERL_NIF_TERM nif_release_module(ErlNifEnv* env, int argc, const ERL_NIF_TERM argv[]) {
    (void)argc;
    iree_module_t* m;
    if (!enif_get_resource(env, argv[0], RES_TYPE, (void**)&m)) {
        return enif_make_badarg(env);
    }
    // Active release. Dtor will run again on GC but the fields are
    // zeroed so release becomes a no-op.
    if (m->session) {
        iree_runtime_session_release(m->session);
        m->session = NULL;
    }
    if (m->device) {
        iree_hal_device_release(m->device);
        m->device = NULL;
    }
    if (m->instance) {
        iree_runtime_instance_release(m->instance);
        m->instance = NULL;
    }
    return enif_make_atom(env, "ok");
}

// ── NIF init ──────────────────────────────────────────────────────────────

static int load(ErlNifEnv* env, void** priv_data, ERL_NIF_TERM load_info) {
    (void)priv_data;
    (void)load_info;
    ErlNifResourceFlags flags = ERL_NIF_RT_CREATE | ERL_NIF_RT_TAKEOVER;
    RES_TYPE = enif_open_resource_type(env, NULL, "iree_module",
                                        module_dtor, flags, NULL);
    return RES_TYPE ? 0 : -1;
}

static ErlNifFunc nif_funcs[] = {
    {"load_module",     2, nif_load_module,     ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"call",            3, nif_call,            ERL_NIF_DIRTY_JOB_CPU_BOUND},
    {"release_module",  1, nif_release_module,  0}
};

ERL_NIF_INIT(Elixir.NxIreeMob.NIF, nif_funcs, load, NULL, NULL, NULL)
