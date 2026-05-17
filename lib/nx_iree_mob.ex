defmodule NxIreeMob do
  @moduledoc """
  Minimal IREE runtime wrapper for Mob apps.

  Loads precompiled .vmfb modules (produced by `iree-compile`) and
  invokes their functions from BEAM. Designed to be the bridge that
  makes IREE's industrial compiler+runtime accessible from Elixir-on-
  mobile.

  ## Example

      vmfb = File.read!("priv/yolov8n_vulkan.vmfb")
      {:ok, m} = NxIreeMob.load_module(:vulkan, vmfb)

      input = File.read!("priv/input.bin")     # 1*3*640*640 f32
      {:ok, out_bytes} =
        NxIreeMob.call(m, "main_graph", [{[1, 3, 640, 640], :f32, input}])

      # out_bytes is 1*84*8400 f32 — YOLO head output
      :ok = NxIreeMob.release_module(m)

  Drivers depend on what IREE was compiled with: `:local_sync`,
  `:local_task` (multi-threaded CPU), `:vulkan`, `:metal`, `:cuda`,
  `:hip`. Mobile builds default to `:local_task` + `:vulkan`.
  """

  alias NxIreeMob.NIF

  @type module_handle :: reference()
  @type tensor_in :: {shape :: [non_neg_integer()], type :: atom(), bytes :: binary()}

  @doc """
  Load a precompiled `.vmfb` into a session on the given device driver.

  Returns an opaque module handle that can be passed to `call/3`.
  """
  @spec load_module(atom() | String.t(), binary()) ::
          {:ok, module_handle()} | {:error, binary()}
  def load_module(driver, vmfb_bytes) when is_atom(driver) or is_binary(driver) do
    NIF.load_module(to_string(driver), vmfb_bytes)
  end

  @doc """
  Invoke a function in a previously-loaded module.

  Inputs are a list of `{shape, type, bytes}` tuples. Returns the
  first output as a binary; multi-output models will need a richer
  API later.
  """
  @spec call(module_handle(), String.t(), [tensor_in()]) ::
          {:ok, binary()} | {:error, binary()}
  def call(handle, fn_name, inputs) when is_reference(handle) and is_binary(fn_name) do
    NIF.call(handle, fn_name, inputs)
  end

  @doc "Release the module eagerly. The GC would do this too, but this is explicit."
  @spec release_module(module_handle()) :: :ok
  def release_module(handle) when is_reference(handle), do: NIF.release_module(handle)
end

defmodule NxIreeMob.NIF do
  @moduledoc false

  @on_load :load_nifs

  def load_nifs do
    path =
      try do
        case :code.priv_dir(:nx_iree_mob) do
          {:error, _} -> ~c"libiree_nif"
          dir when is_list(dir) -> :filename.join(dir, ~c"native/libiree_nif")
        end
      rescue
        _ -> ~c"libiree_nif"
      end

    :erlang.load_nif(path, 0)
  end

  def load_module(_driver, _vmfb), do: :erlang.nif_error(:nif_not_loaded)
  def call(_h, _fn, _inputs), do: :erlang.nif_error(:nif_not_loaded)
  def release_module(_h), do: :erlang.nif_error(:nif_not_loaded)
end
