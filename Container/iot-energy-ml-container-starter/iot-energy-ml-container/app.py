from __future__ import annotations

from datetime import date, timedelta
from typing import List

import numpy as np
from fastapi import FastAPI
from fastapi.responses import JSONResponse
from pydantic import BaseModel, ConfigDict, Field
from sklearn.linear_model import LinearRegression
from sklearn.metrics import mean_absolute_error, mean_squared_error

app = FastAPI(
    title="IoT Energy Linear Regression Engine",
    version="1.1.0",
    description="Experimental seven-day electricity consumption forecasting."
)

MIN_HISTORY_DAYS = 13
WINDOW_DAYS = 7
FORECAST_HORIZON_DAYS = 7
PORT = 8000


class DailyObservation(BaseModel):
    model_config = ConfigDict(extra="ignore")

    date: date
    kwh: float = Field(ge=0, allow_inf_nan=False)
    max_gap_minutes: float | None = Field(default=None, ge=0, allow_inf_nan=False)


class PredictionRequest(BaseModel):
    model_config = ConfigDict(extra="ignore")

    history: List[DailyObservation]


def make_feature(previous_values: list[float]) -> list[float]:
    """
    One predictor: mean consumption of the previous seven days.
    One target: consumption on the following day.
    This gives 6 supervised samples from 13 consecutive daily values.
    """
    if len(previous_values) < WINDOW_DAYS:
        raise ValueError("Seven preceding daily values are required.")

    return [float(np.mean(previous_values[-WINDOW_DAYS:]))]


def build_training_data(values: list[float]) -> tuple[list[list[float]], list[float]]:
    features: list[list[float]] = []
    targets: list[float] = []

    for index in range(WINDOW_DAYS, len(values)):
        features.append(make_feature(values[:index]))
        targets.append(float(values[index]))

    return features, targets


def forecast_seven_days(
    model: LinearRegression,
    historical_values: list[float],
    last_date: date
) -> list[dict]:
    working_values = list(historical_values)
    forecasts: list[dict] = []

    for step in range(1, FORECAST_HORIZON_DAYS + 1):
        forecast_date = last_date + timedelta(days=step)
        feature = make_feature(working_values)
        prediction = float(model.predict([feature])[0])

        # Energy consumption cannot be negative.
        prediction = max(0.0, prediction)

        forecasts.append({
            "day": step,
            "date": forecast_date.isoformat(),
            "predicted_kwh": round(prediction, 4)
        })

        # Recursive forecast: today's prediction is included in
        # the seven-day window used to predict the following day.
        working_values.append(prediction)

    return forecasts


def training_fit_metrics(
    model: LinearRegression,
    x_train: list[list[float]],
    y_train: list[float]
) -> dict:
    """
    These are in-sample fit metrics only, not independent forecast accuracy.
    """
    fitted = model.predict(x_train)
    return {
        "mae_in_sample_kwh": round(
            float(mean_absolute_error(y_train, fitted)), 4
        ),
        "rmse_in_sample_kwh": round(
            float(np.sqrt(mean_squared_error(y_train, fitted))), 4
        ),
        "note": (
            "Metrik dihitung pada data pelatihan yang sama. "
            "Ini bukan hasil validasi atau bukti akurasi prediksi tujuh hari."
        )
    }


@app.get("/health")
def health():
    return {
        "ok": True,
        "service": "iot-energy-ml",
        "runtime": "python",
        "ml_library": "scikit-learn",
        "model": "LinearRegression",
        "forecast_horizon_days": FORECAST_HORIZON_DAYS,
        "minimum_history_days": MIN_HISTORY_DAYS,
        "training_window_days": WINDOW_DAYS,
        "model_status": "waiting_for_history"
    }


@app.post("/predict")
def predict(payload: PredictionRequest):
    if len(payload.history) < MIN_HISTORY_DAYS:
        return JSONResponse(
            status_code=200,
            content={
                "ok": True,
                "status": "insufficient_training_data",
                "service": "iot-energy-ml",
                "model": "LinearRegression",
                "model_trained": False,
                "available_days": len(payload.history),
                "required_days": MIN_HISTORY_DAYS,
                "message": (
                    f"Model memerlukan minimal {MIN_HISTORY_DAYS} hari "
                    "data harian berurutan."
                )
            }
        )

    ordered = sorted(payload.history, key=lambda row: row.date)
    dates = [row.date for row in ordered]
    values = [float(row.kwh) for row in ordered]

    if len(set(dates)) != len(dates):
        return JSONResponse(
            status_code=400,
            content={
                "ok": False,
                "status": "duplicate_dates",
                "message": "Riwayat mengandung tanggal yang berulang."
            }
        )

    gaps = []
    for previous, current in zip(dates, dates[1:]):
        expected = previous + timedelta(days=1)
        if current != expected:
            gaps.append({
                "expected": expected.isoformat(),
                "found": current.isoformat()
            })

    if gaps:
        return JSONResponse(
            status_code=200,
            content={
                "ok": True,
                "status": "history_has_gaps",
                "model_trained": False,
                "message": (
                    "Data harian harus berurutan tanpa tanggal yang hilang. "
                    "Jangan mengisi tanggal yang hilang dengan angka perkiraan."
                ),
                "gaps": gaps[:20]
            }
        )

    x_train, y_train = build_training_data(values)

    # At 13 days, there are exactly 6 supervised samples:
    # 13 daily observations - 7 days used as the first input window.
    if len(x_train) != len(values) - WINDOW_DAYS:
        return JSONResponse(
            status_code=500,
            content={
                "ok": False,
                "status": "training_sample_generation_error"
            }
        )

    model = LinearRegression()
    model.fit(x_train, y_train)

    forecasts = forecast_seven_days(model, values, dates[-1])
    weekly_total = sum(row["predicted_kwh"] for row in forecasts)

    data_quality_warnings = [
        {
            "date": row.date.isoformat(),
            "max_gap_minutes": row.max_gap_minutes,
            "note": (
                "Jeda pembacaan panjang; konsumsi pada tanggal ini "
                "berpotensi kurang tercatat."
            )
        }
        for row in ordered
        if row.max_gap_minutes is not None and row.max_gap_minutes > 15
    ]

    return {
        "ok": True,
        "status": "ok",
        "service": "iot-energy-ml",
        "room_id": "R101",
        "device_id": "ESP32-R101",
        "forecast_type": "weekly_7_day",
        "model_type": "machine_learning",
        "model": "LinearRegression",
        "model_trained": True,
        "training_days": len(values),
        "training_samples": len(x_train),
        "feature": "mean_consumption_previous_7_days",
        "target": "next_day_consumption_kwh",
        "last_observed_date": dates[-1].isoformat(),
        "forecast_start_date": forecasts[0]["date"],
        "forecast_end_date": forecasts[-1]["date"],
        "weekly_total_kwh": round(weekly_total, 4),
        "daily_forecast": forecasts,
        "training_fit": training_fit_metrics(model, x_train, y_train),
        "validation": {
            "status": "not_available",
            "note": (
                "Dengan 13 hari, tersedia 6 sampel pelatihan. "
                "Data belum cukup untuk menguji akurasi prediksi tujuh hari "
                "pada data yang benar-benar terpisah."
            )
        },
        "data_quality_warnings": data_quality_warnings,
        "reliability": "experimental_low",
        "reliability_note": (
            "Ini pelatihan awal eksperimental. Prediksi akan dihitung ulang "
            "ketika riwayat terbaru dikirim kembali oleh Worker. "
            "Keandalan perlu dievaluasi setelah data bertambah."
        )
    }
