"""The bucket of each share for the equity class of SA-CVA, and what a reader
of the capital must know (blueprint/wp/23-xva.md, "SA-CVA with the FX and
equity risk classes")."""

from __future__ import annotations

from typing import Dict, List, Mapping, Sequence, Tuple

from ..xva_schemas import EquityBucketSource

#: "Other sector" of Table 11: where MAR50.70(4) puts an issuer the bank cannot
#: assign to a sector. No other bucket has a higher risk weight.
OTHER_SECTOR = 11

#: Indices put in bucket 12 (qualified, large cap and advanced economy) without
#: being asked: the S&P 500 and its tenth, whose constituents are large US
#: companies in no single sector. Any other index is the caller's to assign:
#: the store has no constituents to check the conditions of MAR21.31 on.
QUALIFIED_INDICES: Dict[str, int] = {"^SPX": 12, "^GSPC": 12, "^XSP": 12}


def equity_buckets(
    tickers: Sequence[str], given: Mapping[str, int]
) -> List[Tuple[int, EquityBucketSource]]:
    """The bucket of each share, 1 to 13, and where it comes from: the
    request, the short list of qualified indices, or nothing."""
    asked = {ticker.upper(): bucket for ticker, bucket in given.items()}
    out: List[Tuple[int, EquityBucketSource]] = []
    for ticker in tickers:
        name = ticker.upper()
        if name in asked:
            out.append((asked[name], "given"))
        elif name in QUALIFIED_INDICES:
            out.append((QUALIFIED_INDICES[name], "index"))
        else:
            out.append((OTHER_SECTOR, "unassigned"))
    return out


def bucket_warnings(
    tickers: Sequence[str],
    buckets: Sequence[Tuple[int, EquityBucketSource]],
    given: Mapping[str, int],
) -> List[str]:
    """What was assumed about the shares' buckets."""
    said: List[str] = []
    pairs = list(zip(tickers, buckets, strict=True))
    unassigned = [t for t, (_, source) in pairs if source == "unassigned"]
    if unassigned:
        said.append(
            f"SA-CVA: the size, region and sector of {', '.join(unassigned)} are not "
            "in the store. MAR50.70 then asks for the other-sector bucket (11), the "
            "highest equity risk weight (70 %); `equity_buckets` gives another one."
            + (
                " Shares of one bucket move together: a gain on one offsets a loss "
                "on another in full."
                if len(unassigned) > 1
                else ""
            )
        )
    indices = [t for t, (_, source) in pairs if source == "index"]
    if indices:
        said.append(
            f"SA-CVA: {', '.join(indices)} is taken as a qualified index (bucket 12). "
            "The weights of its constituents are not in the store, so the conditions "
            "of MAR21.31 were not checked."
        )
    known = {t.upper() for t in tickers}
    unknown = [t for t in given if t.upper() not in known]
    if unknown:
        said.append(
            f"SA-CVA: no option on {', '.join(unknown)} is simulated here: the bucket "
            "given is not used."
        )
    return said


__all__ = ["OTHER_SECTOR", "QUALIFIED_INDICES", "bucket_warnings", "equity_buckets"]
