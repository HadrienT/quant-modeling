"""Constants and errors of the xVA package."""

from __future__ import annotations

from datetime import date
from typing import TYPE_CHECKING

if TYPE_CHECKING:  # pragma: no cover — xva_equity imports the portfolio modules
    pass


#: Notional of the reference trade of every portfolio, USD.
NOTIONAL = 10_000_000.0
#: Notional of the trades in the second currency, EUR: about the same size.
FOREIGN_NOTIONAL = 9_000_000.0
#: The trades that exist only with two currencies.
_FX_KINDS = ("fx_forward", "cross_currency_swap", "cross_currency_basis_swap")
#: The trades on a share: European and digital options, a closed form on every
#: path; options that can be exercised early and payoff scripts, valued by
#: regression.
_EQUITY_KINDS = ("equity_option", "american_option", "equity_digital", "equity_script")
#: Those with no sensitivity: what each is, and why.
_NOT_DIFFERENTIATED = {
    "script": "a script, valued by a regression of its cash flows that is not "
    "differentiated",
    "equity_digital": "a digital option is not differentiated here",
    "equity_script": "a script on a share, valued by a regression that is not "
    "differentiated",
    "resetting_swap": "a cross-currency swap whose notional is reset is not "
    "differentiated here",
}
#: The series the historical dynamics are estimated on, and from when.
HISTORY_SERIES = "DGS3MO"
HISTORY_SINCE = date(1990, 1, 1)
#: The euro short rate of the historical measure of two currencies: the ECB's
#: three-month zero rate of AAA government bonds, the counterpart of the
#: three-month Treasury yield. The ECB publishes it since September 2004.
FOREIGN_HISTORY_SERIES = "EUR.AAA_SPOT_3M"
#: Moody's Baa corporate yield and the ten-year Treasury: their difference is
#: the credit spread with the longest history in the store, which says when
#: credit was stressed (CRE53.51). The ICE BofA spreads start later.
CREDIT_HISTORY_SERIES = ("DBAA", "DGS10")
_BUSINESS_DAYS = 250.0


class XvaUnavailable(RuntimeError):
    """An input the computation needs is not in the store."""


class XvaInputError(ValueError):
    """A request the computation cannot honour as asked."""
