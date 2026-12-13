"""Tenor labels of the Market page's delta-bucketed vol matrix (#599)."""

from app import vol_surface


def _years(days: float) -> float:
    return days / 365.0


def test_two_expiries_rounding_to_the_same_tenor_show_their_day_counts():
    # 15 and 17 days both round to 2W, and AAPL showed two 2W rows (#599).
    labels = vol_surface.tenor_labels([_years(d) for d in (7, 15, 17, 30, 91)])
    assert labels == ["7D", "15D", "17D", "4W", "3M"]


def test_labels_are_unique_on_a_dense_listed_chain():
    # Weeklies for two months, then monthlies and quarterlies: no two rows may
    # share a label.
    days = [
        2,
        5,
        9,
        12,
        16,
        19,
        23,
        26,
        30,
        37,
        44,
        51,
        58,
        86,
        93,
        121,
        182,
        184,
        365,
        730,
    ]
    labels = vol_surface.tenor_labels([_years(d) for d in days])
    assert len(set(labels)) == len(labels)


def test_under_two_weeks_the_label_is_the_day_count():
    assert vol_surface.tenor_label(_years(10)) == "10D"
    assert vol_surface.tenor_label(_years(13)) == "13D"
    assert vol_surface.tenor_label(_years(14)) == "2W"


def test_distinct_labels_are_left_as_they_are():
    labels = vol_surface.tenor_labels([_years(d) for d in (30, 91, 182, 365)])
    assert labels == ["4W", "3M", "6M", "12M"]
