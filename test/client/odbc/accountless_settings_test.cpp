// The settings of the reserved accountless workgroup, express-default: the
// express host and settings, its hints and the connect failures that show them, the refusal of any
// other accountless workgroup, with no driver call, and the attach that reaches it. Every expected
// string is written out here, except the built DuckDB's version and platform in ApplicationName.

// catch.hpp comes first, as in test/client/odbc/.
#include "catch.hpp"

#include "extension_database.hpp"
#include "fake_driver_fixture.hpp"
#include "thrown.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/main/database.hpp"
#include "odbc/connection_settings.hpp"

#include <string>

using namespace duckdb;
using redshift_driver::testing::FakeDiag;
using redshift_test::Capture;
using redshift_test::ExtensionDatabase;
using redshift_test::FakeDriverFixture;
using redshift_test::Thrown;

namespace {

const char *const TRUST_PATH = "/etc/pki/tls/certs/ca-bundle.crt";

//! The keepalive interval: 8 on Windows, which sends 10 probes, else 10.
#ifdef _WIN32
const char *const KEEPALIVE_INTERVAL = "8";
#else
const char *const KEEPALIVE_INTERVAL = "10";
#endif

//! The reserved accountless workgroup in `region`, with the default credential chain.
RedshiftConfig ExpressConfig(const std::string &region) {
	RedshiftConfig config;
	config.region = region;
	config.target = RedshiftTarget::SERVERLESS;
	config.workgroup = "express-default";
	return config;
}

//! The express workgroup's permission hint, as a denied connect shows it.
const std::string EXPRESS_PERMISSION_HINT =
    "Grant it redshift-serverless:GetCredentials and redshift-serverless:DbConnect on "
    "arn:aws:redshift-serverless:<region>:<account>:workgroup/express/<workgroup>.";

//! The express workgroup's availability hint, as a connect that does not find it shows it.
const std::string EXPRESS_AVAILABILITY_HINT =
    "Redshift Serverless with express configuration may not be available in this region; check that REGION names "
    "the region your Express workgroup is in.";

//! What opening a connection with `config` threw, after checking that the driver was never reached.
Thrown RefusalBeforeTheDriver(const RedshiftConfig &config) {
	FakeDriverFixture fixture;
	const auto thrown = Capture([&] { OpenRedshiftConnection(config, fixture.log_sink); });
	CHECK(fixture.fake.SourceCalls() == 0);
	CHECK(fixture.fake.Calls().empty());
	CHECK(fixture.fake.AllocatedHandles().empty());
	return thrown;
}

} // namespace

TEST_CASE("The express workgroup's connection string has the accountless workgroup's settings", "[odbc][accountless]") {
	CHECK(BuildConnectionString(ExpressConfig("us-east-1"), TrustSource {TRUST_PATH}, "v0.4.1") ==
	      "Host={express-default.express.us-east-1.redshift-serverless.amazonaws.com};"
	      "EndPointUrl={https://redshift-serverless.us-east-1.amazonaws.com};Region={us-east-1};Port={5439};"
	      "Database={dev};Workgroup={express-default};IAM={true};Serverless={true};SSLMode={verify-full};"
	      "TrustStore={/etc/pki/tls/certs/ca-bundle.crt};CaFile={/etc/pki/tls/certs/ca-bundle.crt};"
	      "LoginTimeout={45};StreamingCursorRows={2048};UseDeclareFetch={0};CscEnable={0};Compression={zstd};"
	      "MaxVarcharSize={0};KeepAlive={1};KeepAliveIdle={30};KeepAliveInterval={" +
	          std::string(KEEPALIVE_INTERVAL) +
	          "};KeepAliveCount={6};LogLevel={0};ApplicationName={duckdb_redshift/v0.4.1 duckdb/" +
	          DuckDB::LibraryVersion() + " " + DuckDB::Platform() + "};DisableCache={true};");
}

TEST_CASE("The express workgroup's host, endpoint and Region follow the region, and a profile is last",
          "[odbc][accountless]") {
	auto config = ExpressConfig("eu-west-1");
	config.profile = "analytics";
	const auto text = BuildConnectionString(config, TrustSource {TRUST_PATH}, "v0.4.1");
	CHECK(StringUtil::StartsWith(text, "Host={express-default.express.eu-west-1.redshift-serverless.amazonaws.com};"
	                                   "EndPointUrl={https://redshift-serverless.eu-west-1.amazonaws.com};"
	                                   "Region={eu-west-1};"));
	CHECK(StringUtil::EndsWith(text, ";DisableCache={true};Profile={analytics};"));
}

TEST_CASE("The express workgroup's settings carry its own hints, and it may resume from idle", "[odbc][accountless]") {
	const auto settings = ResolveTarget(ExpressConfig("us-east-1"));
	CHECK(settings.workgroup == "express-default");
	CHECK(settings.database == "dev");
	CHECK(settings.hints.noun == "workgroup");
	CHECK(settings.hints.resumes_when_idle);
	// It is named without an account, so a failure to reach it gives no port hint.
	CHECK_FALSE(settings.hints.default_port);
	CHECK(settings.hints.permission == EXPRESS_PERMISSION_HINT);
	CHECK(settings.hints.availability == EXPRESS_AVAILABILITY_HINT);
}

TEST_CASE("An accountless workgroup other than express-default never reaches the driver", "[odbc][accountless]") {
	auto config = ExpressConfig("us-east-1");
	config.workgroup = "analytics";
	CHECK(RefusalBeforeTheDriver(config) == Thrown {ExceptionType::INVALID_INPUT,
	                                                "Invalid Redshift target: the only Serverless workgroup reached "
	                                                "without an account is the express workgroup, express-default"});
}

TEST_CASE("The express workgroup takes no database, as its settings fix it to dev", "[odbc][accountless]") {
	auto config = ExpressConfig("us-east-1");
	config.database = "sales";
	CHECK(RefusalBeforeTheDriver(config) ==
	      Thrown {ExceptionType::INVALID_INPUT, "Invalid Redshift target: a Serverless workgroup without an account "
	                                            "takes no database, as its settings fix it"});
}

TEST_CASE("The express workgroup takes no port, as its settings fix it", "[odbc][accountless]") {
	auto config = ExpressConfig("us-east-1");
	config.endpoint_port = 5440;
	CHECK(RefusalBeforeTheDriver(config) ==
	      Thrown {ExceptionType::INVALID_INPUT, "Invalid Redshift target: a Serverless workgroup without an account "
	                                            "takes no port, as its settings fix it"});
}

TEST_CASE("express-default with an account is an ordinary account-backed workgroup", "[odbc][accountless]") {
	auto config = ExpressConfig("us-east-1");
	config.account_id = "012345678901";
	const auto settings = ResolveTarget(config);
	CHECK(settings.host == "express-default.012345678901.us-east-1.redshift-serverless.amazonaws.com");
	CHECK(settings.hints.permission == "Grant it redshift-serverless:GetCredentials on "
	                                   "arn:aws:redshift-serverless:<region>:<account>:workgroup/<workgroup-id>.");
}

TEST_CASE("A connection to the express workgroup names its host in Target()", "[odbc][accountless]") {
	FakeDriverFixture fixture;
	auto connection = OpenRedshiftConnection(ExpressConfig("us-east-1"), fixture.log_sink);
	CHECK(connection->Target() ==
	      "express-default.express.us-east-1.redshift-serverless.amazonaws.com (region us-east-1, workgroup "
	      "express-default)");
}

TEST_CASE("A denied connect to the express workgroup names its actions and resource", "[odbc][accountless]") {
	FakeDriverFixture fixture;
	fixture.fake.SetConnectOutcome(SQL_ERROR, {FakeDiag {"42501", 0, "permission denied", {}}});

	CHECK(Capture([&] { OpenRedshiftConnection(ExpressConfig("us-east-1"), fixture.log_sink); }) ==
	      Thrown {ExceptionType::IO, "Could not connect to Redshift at "
	                                 "express-default.express.us-east-1.redshift-serverless.amazonaws.com (region "
	                                 "us-east-1, workgroup express-default): the AWS identity is not allowed to "
	                                 "connect to the workgroup.\n" +
	                                     EXPRESS_PERMISSION_HINT + "\nSQLSTATE: 42501"});
}

TEST_CASE("A missing express workgroup's message gives the express availability hint", "[odbc][accountless]") {
	FakeDriverFixture fixture;
	fixture.fake.SetConnectOutcome(
	    SQL_ERROR, {FakeDiag {"HY000",
	                          0,
	                          "[Redshift][ODBC Driver][Server][860:8:IAMConnectionError]: ResourceNotFoundException: "
	                          "Serverless workgroup express-default not found.",
	                          {}}});

	CHECK(Capture([&] { OpenRedshiftConnection(ExpressConfig("us-east-1"), fixture.log_sink); }) ==
	      Thrown {ExceptionType::IO, "Could not connect to Redshift at "
	                                 "express-default.express.us-east-1.redshift-serverless.amazonaws.com (region "
	                                 "us-east-1, workgroup express-default): the Redshift workgroup was not found.\n" +
	                                     EXPRESS_AVAILABILITY_HINT + "\nSQLSTATE: HY000"});
}

TEST_CASE("redshift_query on an attach of the express workgroup with no account sends that workgroup's settings",
          "[odbc][accountless]") {
	// The path a user takes: the attach accepts the reserved workgroup without ACCOUNT_ID, and
	// connects with its settings.
	FakeDriverFixture fixture;
	ExtensionDatabase database;
	database.Run("ATTACH '' AS rs (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER aws_default_chain, "
	             "WORKGROUP 'express-default')");

	database.Run("SELECT * FROM redshift_query('rs', 'SELECT 1')");
	const auto sent = fixture.fake.LastConnectionString();
	CHECK(StringUtil::StartsWith(sent, "Host={express-default.express.us-east-1.redshift-serverless.amazonaws.com};"));
	CHECK(sent.find(";Database={dev};") != std::string::npos);
	CHECK(sent.find(";Workgroup={express-default};") != std::string::npos);
	// Every setting is `keyword={value};`, and no value here holds a semicolon.
	const auto settings = StringUtil::Split(sent, ';');
	CHECK(settings.size() > 20);
	for (const auto &setting : settings) {
		INFO(setting);
		CHECK_FALSE(IsKerberosOrGssKeyword(setting.substr(0, setting.find('='))));
	}
}

namespace {

//! How many SQLDriverConnect calls the fake has seen.
size_t DriverConnects(FakeDriverFixture &fixture) {
	size_t connects = 0;
	for (const auto &call : fixture.fake.Calls()) {
		connects += call.entry_point == "SQLDriverConnect";
	}
	return connects;
}

//! The connection string the ATTACH `sql` sent: an ATTACH opens its session, so it makes exactly one
//! SQLDriverConnect of its own, and the string is never one an earlier ATTACH left.
std::string SentBy(FakeDriverFixture &fixture, ExtensionDatabase &database, const std::string &sql) {
	INFO(sql);
	const auto before = DriverConnects(fixture);
	database.Run(sql);
	REQUIRE(DriverConnects(fixture) == before + 1);
	const auto sent = fixture.fake.LastConnectionString();
	REQUIRE_FALSE(sent.empty());
	return sent;
}

} // namespace

TEST_CASE("an attach that names no target sends the express workgroup's settings, as WORKGROUP 'express-default' does",
          "[odbc][accountless]") {
	FakeDriverFixture fixture;
	ExtensionDatabase database;
	const auto none = SentBy(fixture, database,
	                         "ATTACH '' AS rs_none (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER "
	                         "aws_default_chain)");
	CHECK(StringUtil::StartsWith(none, "Host={express-default.express.us-east-1.redshift-serverless.amazonaws.com};"
	                                   "EndPointUrl={https://redshift-serverless.us-east-1.amazonaws.com};"
	                                   "Region={us-east-1};Port={5439};Database={dev};Workgroup={express-default};"));
	CHECK(none == SentBy(fixture, database,
	                     "ATTACH '' AS rs_named (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER "
	                     "aws_default_chain, WORKGROUP 'express-default')"));
}

TEST_CASE("an attach that names no target follows its region, and a named profile is last", "[odbc][accountless]") {
	FakeDriverFixture fixture;
	ExtensionDatabase database;
	const auto sent = SentBy(fixture, database,
	                         "ATTACH '' AS rs (TYPE redshift, REGION 'eu-west-1', CREDENTIAL_PROVIDER profile, "
	                         "PROFILE 'analytics')");
	CHECK(StringUtil::StartsWith(sent, "Host={express-default.express.eu-west-1.redshift-serverless.amazonaws.com};"
	                                   "EndPointUrl={https://redshift-serverless.eu-west-1.amazonaws.com};"
	                                   "Region={eu-west-1};Port={5439};Database={dev};Workgroup={express-default};"));
	CHECK(StringUtil::EndsWith(sent, ";DisableCache={true};Profile={analytics};"));
}

TEST_CASE("the express workgroup's endpoint and long-form ARN as a path reach the host an attach with no target does",
          "[odbc][accountless]") {
	// A path names the workgroup by its endpoint label, express, so its settings are a labelled
	// workgroup's, not the accountless workgroup's; the connection string they send is the same.
	FakeDriverFixture fixture;
	ExtensionDatabase database;
	const auto none = SentBy(fixture, database,
	                         "ATTACH '' AS rs_none (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER "
	                         "aws_default_chain)");
	const auto uri = SentBy(fixture, database,
	                        "ATTACH 'redshift://express-default.express.us-east-1.redshift-serverless.amazonaws.com' "
	                        "AS rs_uri (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER aws_default_chain)");
	const auto arn = SentBy(fixture, database,
	                        "ATTACH 'arn:aws:redshift-serverless:us-east-1:012345678901:workgroup/express/"
	                        "express-default' AS rs_arn (TYPE redshift, CREDENTIAL_PROVIDER aws_default_chain)");
	CHECK(uri == none);
	CHECK(arn == none);
}

TEST_CASE("the express workgroup's endpoint named by a path with a database connects to that database",
          "[odbc][accountless]") {
	// The labelled endpoint's settings take the path's database, where the accountless form fixes dev.
	FakeDriverFixture fixture;
	ExtensionDatabase database;
	const auto sent = SentBy(fixture, database,
	                         "ATTACH 'redshift://express-default.express.us-east-1.redshift-serverless.amazonaws.com/"
	                         "sales' AS rs (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER aws_default_chain)");
	CHECK(StringUtil::StartsWith(sent, "Host={express-default.express.us-east-1.redshift-serverless.amazonaws.com};"
	                                   "EndPointUrl={https://redshift-serverless.us-east-1.amazonaws.com};"
	                                   "Region={us-east-1};Port={5439};Database={sales};Workgroup={express-default};"));
}
