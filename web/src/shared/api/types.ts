import type { components } from "./schema.gen";

/** Convenience aliases over the generated component schemas. */
export type Schemas = components["schemas"];

export type PricingResponse = Schemas["PricingResponse"];
export type ConvergenceResponse = Schemas["ConvergenceResponse"];
export type ModelChoice = Schemas["ModelChoice"];
export type ModelOverrides = Schemas["ModelOverrides"];
export type InfrastructureResponse = Schemas["InfrastructureResponse"];
export type InfrastructureDataset = Schemas["InfrastructureDataset"];
export type ModelRecommendation = Schemas["ModelRecommendation"];
/** The model a scripted payoff is requested under ("auto" = chosen for it). */
export type ScriptModel = Schemas["ScriptRequest"]["model"];
export type Greeks = Schemas["Greeks"];
export type BondAnalytics = Schemas["BondAnalytics"];

export type CleanedIVSurfaceResponse = Schemas["CleanedIVSurfaceResponse"];
export type DeltaBucketRow = Schemas["DeltaBucketRow"];
export type DeltaSurfaceResponse = Schemas["DeltaSurfaceResponse"];
export type LocalVolSurfaceResponse = Schemas["LocalVolSurfaceResponse"];
export type RatesOverviewResponse = Schemas["RatesOverviewResponse"];
export type RatesHistoryResponse = Schemas["RatesHistoryResponse"];
export type GovernmentCurveResponse = Schemas["GovernmentCurveResponse"];
export type BenchmarkRate = Schemas["BenchmarkRate"];
export type RateCurrency = RatesOverviewResponse["currency"];
export type MarketHistoryResponse = Schemas["MarketHistoryResponse"];
export type MarketInfo = Schemas["MarketInfo"];
export type MarketId = MarketInfo["id"];
export type TickerInfo = Schemas["TickerInfo"];

export type CreditSpreadsResponse = Schemas["CreditSpreadsResponse"];

export type RatesQuoteSet = Schemas["RatesQuoteSetResponse"];
export type RatesQuoteSetId = RatesQuoteSet["id"];
export type RatesCurveQuotes = Schemas["RatesCurveQuotes"];
export type RatesCurvesResponse = Schemas["RatesCurvesResponse"];
export type RatesTradeStats = Schemas["RatesTradeStats"];
export type SwapInput = Schemas["SwapInput"];
export type SwaptionInput = Schemas["SwaptionInput"];
export type SwaptionVolInput = Schemas["SwaptionVolInput"];
export type SwapPricingRequest = Schemas["SwapPricingRequest"];
export type SwapPricingResponse = Schemas["SwapPricingResponse"];
export type SwaptionPricingRequest = Schemas["SwaptionPricingRequest"];
export type SwaptionPricingResponse = Schemas["SwaptionPricingResponse"];
export type SpreadHistoryResponse = Schemas["SpreadHistoryResponse"];
export type CompanySummary = Schemas["CompanySummary"];
export type FundamentalsResponse = Schemas["FundamentalsResponse"];
export type StatementRow = Schemas["StatementRow"];
export type FigureCell = Schemas["FigureCell"];
export type StructuralResponse = Schemas["StructuralResponse"];
export type MethodologySection = Schemas["MethodologySection"];

export type MakerStatus = Schemas["MakerStatus"];
export type MakerAccount = Schemas["MakerAccount"];
export type MakerDays = Schemas["MakerDays"];
export type MakerDay = Schemas["MakerDay"];
export type MakerMinutes = Schemas["MakerMinutes"];
export type MakerFills = Schemas["MakerFills"];
export type MakerCalibration = Schemas["MakerCalibration"];

export type FrtbPortfolios = Schemas["FrtbPortfoliosResponse"];
export type FrtbEvidence = Schemas["FrtbEvidence"];
export type FrtbTextCheck = Schemas["FrtbTextCheck"];
export type FrtbRequest = Schemas["FrtbRequest"];
export type FrtbResponse = Schemas["FrtbResponse"];
export type FrtbCapital = Schemas["FrtbCapital"];
export type FrtbRulesId = FrtbCapital["rules"];
export type FrtbPortfolioId = FrtbResponse["portfolio"];

export type XvaRequest = Schemas["XvaRequest"];
export type XvaResponse = Schemas["XvaResponse"];
export type XvaPortfolios = Schemas["XvaPortfoliosResponse"];
export type XvaPortfolioId = XvaResponse["portfolio"];
export type XvaRating = NonNullable<XvaRequest["counterparty_rating"]>;
export type XvaExposure = Schemas["PricingExposure"];
export type XvaProfile = Schemas["ExposureProfileOut"];
export type XvaMarket = Schemas["XvaMarket"];
export type XvaAdjustments = Schemas["Adjustments"];
export type XvaTrade = Schemas["XvaTrade"];
export type XvaCapital = Schemas["CapitalOut"];
export type XvaEstimate = Schemas["Estimate"];
export type XvaSensitivitiesRequest = Schemas["XvaSensitivitiesRequest"];
export type XvaSensitivities = Schemas["XvaSensitivitiesResponse"];
export type XvaQuoteRisk = Schemas["AdjustmentRisks"];
export type XvaForeignMarket = Schemas["ForeignMarket"];
export type XvaEquityMarket = Schemas["EquityMarket"];
export type XvaEquityCorrelation = Schemas["EquityCorrelation"];
export type PortfolioXvaRequest = Schemas["PortfolioXvaRequest"];
export type PortfolioXvaSensitivitiesRequest =
	Schemas["PortfolioXvaSensitivitiesRequest"];

// FastAPI splits models used for both request and response bodies.
export type Portfolio = Schemas["Portfolio-Output"];
export type PortfolioInput = Schemas["Portfolio-Input"];
export type Position = Schemas["Position-Output"];
export type PositionInput = Schemas["Position-Input"];
export type PortfolioSummary = Schemas["PortfolioSummary"];
export type AccountExport = Schemas["AccountExport"];

export type BacktestUniverse = Schemas["UniverseResponse"];
export type BacktestAsset = Schemas["Asset"];
export type BacktestConfiguration = Schemas["Configuration"];
export type BacktestStrategyRequest = Schemas["StrategyRequest"];
export type BacktestStrategy = Schemas["StrategyResponse"];
export type BacktestValidationRequest = Schemas["ValidationRequest"];
export type BacktestValidation = Schemas["ValidationResponse"];
export type BacktestRun = Schemas["Run"];
export type BacktestReport = Schemas["Report"];
/** A figure of the backtest engine: never without its interval, the method
 * that produced the interval, and its convention. */
export type BacktestMetric = Schemas["Metric"];
export type BacktestHedgingRequest = Schemas["HedgingRequest"];
export type BacktestHedgingWorld = Schemas["HedgingWorld"];
export type BacktestHedging = Schemas["HedgingResponse"];
export type BacktestHedgeResult = Schemas["HedgeResult"];
export type BacktestTask = Schemas["TaskStatus"];
export type BacktestRiskModelRequest = Schemas["RiskModelRequest"];
export type BacktestRiskModel = Schemas["RiskModelResponse"];
/** A strategy script over listed options on their end-of-day history (B18). */
export type BacktestOptionsRequest = Schemas["OptionStrategyRequest"];
export type BacktestOptions = Schemas["OptionStrategyResponse"];
/** An option strategy started on each day of one of its cycles. */
export type BacktestOptionStarts = Schemas["OptionStartsResponse"];
/** The days one source has the option chains of a root for. */
export type OptionHistory = Schemas["OptionHistory"];
/** The strategy report of quant-backtest B14 (ADR-016): every figure with its
 * interval, every chart as series, every omission with its reason. */
export type BacktestStrategyReport = Schemas["StrategyReportResponse"];
export type BacktestReportSection = Schemas["ReportSection"];
export type BacktestReportChart = Schemas["ReportChart"];
export type BacktestReportTable = Schemas["ReportTable"];
/** A strategy script of quant-backtest B11 and the data it runs on (issue 622). */
export type BacktestScriptRequest = Schemas["StrategyScriptRequest"];
export type BacktestScript = Schemas["StrategyScriptResponse"];
/** A report promoted to quant-trading, or the checks that refuse it
 * (ADR-012): the package is `quant-trading.promotion.v1`. */
export type BacktestPromotion = Schemas["PromotionResponse"];
export type BacktestPromotionCheck = Schemas["PromotionCheck"];
export type ResearchFamily = Schemas["ResearchFamily"];
export type LedgerTrial = Schemas["LedgerTrial"];
export type ReportTrials = Schemas["ReportTrials"];

export type AuthResponse = Schemas["AuthResponse"];

export type SimulationModel = Schemas["SimulationModel"];
export type BSPathRequest = Schemas["BSPathRequest"];
export type SABRPathRequest = Schemas["SABRPathRequest"];
export type ModelPathRequest = Schemas["ModelPathRequest"];
export type HestonParams = Schemas["HestonParams"];
export type SimulationPathsResponse = Schemas["SimulationPathsResponse"];
export type SimulationCalibrateRequest = Schemas["SimulationCalibrateRequest"];
export type DistributionRequest = Schemas["DistributionRequest"];
export type DistributionResponse = Schemas["DistributionResponse"];
export type SmileOut = Schemas["SmileOut"];
export type SimulationCalibrateResponse =
	Schemas["SimulationCalibrateResponse"];
export type FxCurrency = Schemas["FxOverviewResponse"]["base"];
export type FxOverviewResponse = Schemas["FxOverviewResponse"];
export type FxHistoryResponse = Schemas["FxHistoryResponse"];
export type FxCorrelationResponse = Schemas["FxCorrelationResponse"];

// Portfolio ledger and its valuation (MTM, daily P&L).
export type Instrument = Schemas["Instrument-Output"];
export type Counterparty = Schemas["Counterparty-Output"];
export type NettingSet = Schemas["NettingSet"];
export type CsaTerms = Schemas["CsaInput"];
export type EquitySpec = Schemas["EquitySpec"];
export type DerivativeSpec = Schemas["DerivativeSpec"];
export type RateFxSpec = Schemas["RateFxSpec"];
export type ScriptSpec = Schemas["ScriptSpec"];
export type ScriptQuoteRequest = Schemas["ScriptQuoteRequest"];
export type ScriptQuote = Schemas["ScriptQuote"];
export type RateFxDraft = Schemas["RateFxDraft"];
export type RateFxQuote = Schemas["RateFxQuote"];
export type Trade = Schemas["Trade"];
export type PortfolioCurrency = Portfolio["base_currency"];
export type PortfolioSnapshot = Schemas["SnapshotResponse"];
export type PortfolioStress = Schemas["StressResponse"];
export type PortfolioStressScenario = Schemas["StressScenarioView"];
export type PortfolioVarTask = Schemas["VarTask"];
export type PortfolioVar = Schemas["VarResponse"];
export type PositionMark = Schemas["PositionMark"];
export type MarkInput = Schemas["InputView"];
export type PortfolioHistory = Schemas["HistoryResponse"];
export type PnlWindow = NonNullable<Schemas["HistoryRequest"]["window"]>;
export type TickerClose = Schemas["CloseResponse"];
export type DemoPortfolio = Schemas["DemoPortfolio"];
export type PositionModel = Schemas["ModelView"];
