from __future__ import annotations

import json
from typing import Iterable, cast

import torch
from torch import Tensor

import gguf
import numpy as np

from .base import LazyTorchTensor, ModelBase, TextModel
from .qwen import _LinearAttentionVReorderBase, _Qwen35MRopeMixin
from .qwen3vl import Qwen3VLVisionModel


def _get_qwen4_vocab_base_pre(model: TextModel, tokenizer) -> str:
    res = TextModel.get_vocab_base_pre(model, tokenizer)
    # Qwen4 hashes like Qwen3.5 but is tiktoken-encoded (ignore_merges)
    tokenizer_json = model.dir_model / "tokenizer.json"
    if res == "qwen35" and tokenizer_json.is_file():
        with open(tokenizer_json, encoding="utf-8") as f:
            if json.load(f).get("model", {}).get("ignore_merges"):
                res = "qwen4"
    return res


@ModelBase.register("Qwen4ExpForConditionalGeneration", "Qwen4ExpForCausalLM",
                    "Qwen4MoeForConditionalGeneration", "Qwen4MoeForCausalLM",
                    "Qwen4ForConditionalGeneration", "Qwen4ForCausalLM")
@ModelBase.example("Qwen/Qwen3.8-Flash-Next")
class Qwen4ExpTextModel(_Qwen35MRopeMixin, _LinearAttentionVReorderBase):
    """Qwen3.8-Flash-Next.

    Shares the Qwen3.5 gated delta net and interleaved mrope, and adds three things:
    hyper-connections in place of every layer norm, QSA sparse attention on the full
    attention layers, and PLE n-gram hash embeddings on a single layer.
    """

    model_arch = gguf.MODEL_ARCH.QWEN4EXP

    # the MTP head: one full-attention QSA block after the trunk, fed by the trunk's hc-wide residual
    supports_mtp_export = True

    # MTP tensors the shared Qwen remapper does not know
    _MTP_EXTRA = {
        "fc_embedding":           "nextn_fc_embedding",
        "fc_hidden":              "nextn_fc_hidden",
        "hyper_connection_mixer": "nextn_hc_head",
    }

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        # only the shard names, so the table itself is never held
        self._ple_shards: dict[int, str] = {}
        self._ple_row_dim: int | None = None
        self._mtp_fc: dict[str, Tensor] = {}
        self._ple_scale: float | None = None

    def dequant_model(self):
        # FP8 checkpoints: all n-gram shards share one scale, stored under the parent module name
        # there is no "ngram_embedding.weight", so the generic FP8 pass drops it or cannot map it
        for name in list(self.model_tensors):
            if name.endswith(".ngram_embedding.weight_scale"):
                scale = LazyTorchTensor.to_eager(self.model_tensors.pop(name)()).float().flatten()
                if scale.numel() != 1:
                    raise ValueError(f"PLE scale {name!r} must be a scalar, got {scale.numel()} values")
                self._ple_scale = float(scale[0])
        super().dequant_model()

    def set_vocab(self):
        # no tokenizer.json at the root: load the one in tokenizer-compat/
        compat = self.dir_model / "tokenizer-compat"
        if (self.dir_model / "tokenizer.json").is_file() or not (compat / "tokenizer.json").is_file():
            TextModel.set_vocab(self)
            return
        dir_model = self.dir_model
        self.dir_model = compat
        try:
            TextModel.set_vocab(self)
        finally:
            self.dir_model = dir_model

    def get_vocab_base_pre(self, tokenizer) -> str:
        return _get_qwen4_vocab_base_pre(self, tokenizer)

    def _has_fp8_source_scale(self, name: str) -> bool:
        if ".ngram_embedding.shard_" in name:
            prefix = name.split(".ngram_embedding.shard_")[0]
            return prefix + ".ngram_embedding.weight_scale" in self.model_tensors or self._ple_scale is not None
        return super()._has_fp8_source_scale(name)

