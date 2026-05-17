defmodule NxIreeMob.MixProject do
  use Mix.Project

  def project do
    [
      app: :nx_iree_mob,
      version: "0.0.1",
      elixir: "~> 1.17",
      start_permanent: Mix.env() == :prod,
      deps: deps()
    ]
  end

  def application do
    [extra_applications: [:logger]]
  end

  defp deps do
    [
      {:nx, "~> 0.10"}
    ]
  end
end
