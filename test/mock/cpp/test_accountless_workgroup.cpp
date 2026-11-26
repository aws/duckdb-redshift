// The reserved accountless workgroup: its name is one host label, and on the SQL surface, end to end
// through ATTACH, it resolves without ACCOUNT_ID, from WORKGROUP or from an ATTACH that names no
// target, and nothing else changes.

#include "catch.hpp"

#include "aws_secret_stand_ins.hpp"
#include "duckdb.hpp"
#include "duckdb/main/attached_database.hpp"
#include "duckdb/main/database_manager.hpp"
#include "redshift_extension.hpp"
#include "redshift_transport.hpp"
#include "redshift_config_options.hpp"
#include "storage/redshift_catalog.hpp"
#include "test_util.hpp"

using namespace duckdb;

namespace {

const string RESERVED = RESERVED_ACCOUNTLESS_WORKGROUP;

//! An in-memory database with the extension loaded. Persistent secrets are off, so a secret stored
//! in ~/.duckdb/stored_secrets never reaches a test.
struct Fixture {
	DuckDB db {nullptr, redshift_test::NoPersistentSecrets().get()};
	Connection con {db};

	Fixture() {
		db.LoadStaticExtension<RedshiftExtension>();
	}

	//! The configuration the handle named `handle` holds.
	RedshiftConfig HandleConfig(const string &handle) {
		RedshiftConfig config;
		con.context->RunFunctionInTransaction([&] {
			auto attached = DatabaseManager::Get(*con.context).GetDatabase(*con.context, Identifier(handle));
			REQUIRE(attached);
			config = attached->GetCatalog().Cast<RedshiftCatalog>().Config();
		});
		return config;
	}
};

//! The accountless form that crosses the transport interface for the reserved workgroup.
void CheckReserved(const RedshiftConfig &config) {
	CHECK(config.region == "us-east-1");
	CHECK(config.target == RedshiftTarget::SERVERLESS);
	CHECK(config.workgroup == RESERVED);
	CHECK(config.account_id.empty());
	CHECK(config.cluster.empty());
	CHECK(config.database.empty());
	CHECK(config.endpoint_port == 0);
	CHECK(config.endpoint_label.empty());
}

const char *const CHAIN = "REGION 'us-east-1', CREDENTIAL_PROVIDER aws_default_chain";

} // namespace

TEST_CASE("the reserved accountless workgroup is one lowercase host label", "[accountless]") {
	// The ODBC client builds the Express host from it, so it is a single lowercase DNS label.
	REQUIRE(!RESERVED.empty());
	CHECK(RESERVED.size() <= 63);
	CHECK(RESERVED.front() != '-');
	CHECK(RESERVED.back() != '-');
	for (const char c : RESERVED) {
		INFO(c);
		CHECK(((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'));
	}
}

TEST_CASE("the reserved workgroup resolves without ACCOUNT_ID from options", "[accountless][attach]") {
	Fixture f;
	redshift_test::Run(
	    f.con, StringUtil::Format("ATTACH '' AS rs_options (TYPE redshift, %s, WORKGROUP '%s')", CHAIN, RESERVED));
	CheckReserved(f.HandleConfig("rs_options"));
}

TEST_CASE("a different accountless name follows the ordinary refusal", "[accountless][attach]") {
	Fixture f;
	const string refusal = "Missing required parameter 'ACCOUNT_ID': WORKGROUP needs the 12-digit ID of the AWS "
	                       "account that owns the workgroup";
	// Matched exactly: no other letter case, no padding, no other name.
	for (auto &name : {string("wg"), StringUtil::Upper(RESERVED), RESERVED + " ", " " + RESERVED, RESERVED + "-2",
	                   "x-" + RESERVED}) {
		INFO(name);
		CHECK(redshift_test::ErrorOf(f.con, StringUtil::Format("ATTACH '' AS rs (TYPE redshift, %s, "
		                                                       "WORKGROUP '%s')",
		                                                       CHAIN, name))
		          .find("Cannot attach rs: " + refusal) != string::npos);
	}
}

TEST_CASE("the reserved name with ACCOUNT_ID is an ordinary Serverless workgroup", "[accountless][attach]") {
	Fixture f;
	redshift_test::Run(f.con, StringUtil::Format("ATTACH '' AS rs (TYPE redshift, %s, WORKGROUP '%s', "
	                                             "ACCOUNT_ID '012345678901', DATABASE 'sales')",
	                                             CHAIN, RESERVED));
	auto config = f.HandleConfig("rs");
	CHECK(config.target == RedshiftTarget::SERVERLESS);
	CHECK(config.workgroup == RESERVED);
	CHECK(config.account_id == "012345678901");
	CHECK(config.database == "sales");
}

TEST_CASE("DATABASE with the reserved workgroup is refused", "[accountless][attach]") {
	Fixture f;
	const string refusal =
	    "Invalid parameter 'DATABASE': it is not valid with a WORKGROUP given without ACCOUNT_ID, whose database is "
	    "fixed";
	CHECK(redshift_test::ErrorOf(f.con, StringUtil::Format("ATTACH '' AS rs (TYPE redshift, %s, WORKGROUP "
	                                                       "'%s', DATABASE 'sales')",
	                                                       CHAIN, RESERVED))
	          .find("Cannot attach rs: " + refusal) != string::npos);
}

TEST_CASE("an ATTACH with no target and no DATABASE reaches the reserved workgroup", "[accountless][attach]") {
	RedshiftConfigOptions no_target;
	ApplyTargetDefaults(no_target);
	CHECK(no_target.workgroup == RESERVED);
	// DATABASE alone, ACCOUNT_ID alone and CLUSTER are left as they are.
	for (auto field :
	     {&RedshiftConfigOptions::database, &RedshiftConfigOptions::account_id, &RedshiftConfigOptions::cluster}) {
		RedshiftConfigOptions options;
		options.*field = "x";
		ApplyTargetDefaults(options);
		CHECK(options.workgroup.empty());
	}
	Fixture f;
	redshift_test::Run(f.con, StringUtil::Format("ATTACH '' AS rs_none (TYPE redshift, %s)", CHAIN));
	// The same fields as WORKGROUP with the reserved name.
	CheckReserved(f.HandleConfig("rs_none"));
}

TEST_CASE("an ATTACH with only SECRET reaches the reserved workgroup in the secret's region", "[accountless][attach]") {
	Fixture f;
	redshift_test::RegisterAwsSecretStandIns(*f.db.instance);
	redshift_test::Run(f.con, "CREATE SECRET s (TYPE aws, KEY_ID 'k', SECRET 's', REGION 'us-east-1')");
	redshift_test::Run(f.con, "ATTACH '' AS rs_secret (TYPE redshift, SECRET s)");
	auto config = f.HandleConfig("rs_secret");
	CheckReserved(config);
	CHECK(config.aws_secret == "s");
}

TEST_CASE("an ATTACH with no target and a named profile reaches the reserved workgroup with that profile",
          "[accountless][attach]") {
	Fixture f;
	redshift_test::Run(f.con, "ATTACH '' AS rs_profile (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER "
	                          "profile, PROFILE 'analytics')");
	auto config = f.HandleConfig("rs_profile");
	CheckReserved(config);
	CHECK(config.profile == "analytics");
	CHECK(config.aws_secret.empty());
}

TEST_CASE("an ATTACH with no target and SECRET takes REGION over the secret's region", "[accountless][attach]") {
	Fixture f;
	redshift_test::RegisterAwsSecretStandIns(*f.db.instance);
	redshift_test::Run(f.con, "CREATE SECRET s (TYPE aws, KEY_ID 'k', SECRET 's', REGION 'eu-west-1')");
	redshift_test::Run(f.con, "ATTACH '' AS rs_region (TYPE redshift, SECRET s, REGION 'us-east-1')");
	auto config = f.HandleConfig("rs_region");
	CheckReserved(config);
	CHECK(config.aws_secret == "s");
	CHECK(config.profile.empty());
}

TEST_CASE("an ATTACH with only SECRET naming an s3 secret reaches the reserved workgroup", "[accountless][attach]") {
	Fixture f;
	redshift_test::RegisterAwsSecretStandIns(*f.db.instance);
	redshift_test::Run(f.con, "CREATE SECRET s3s (TYPE s3, KEY_ID 'k', SECRET 's', REGION 'us-east-1')");
	redshift_test::Run(f.con, "ATTACH '' AS rs_s3 (TYPE redshift, SECRET s3s)");
	auto config = f.HandleConfig("rs_s3");
	CheckReserved(config);
	CHECK(config.aws_secret == "s3s");
}

TEST_CASE("the reserved workgroup's endpoint named by a path is a labelled endpoint that takes DATABASE",
          "[accountless][attach]") {
	// A path's endpoint label is read before the reserved-name rules, so the reserved workgroup named by its
	// express endpoint is never taken for the accountless form: it keeps its label and the path's database.
	Fixture f;
	redshift_test::Run(f.con, "ATTACH 'redshift://express-default.express.us-east-1.redshift-serverless.amazonaws.com/"
	                          "sales' AS rs_path (TYPE redshift, REGION 'us-east-1', CREDENTIAL_PROVIDER "
	                          "aws_default_chain)");
	const auto config = f.HandleConfig("rs_path");
	CHECK(config.region == "us-east-1");
	CHECK(config.target == RedshiftTarget::SERVERLESS);
	CHECK(config.workgroup == RESERVED);
	CHECK(config.endpoint_label == "express");
	CHECK(config.account_id.empty());
	CHECK(config.cluster.empty());
	CHECK(config.database == "sales");
	CHECK(config.endpoint_port == 0);
}
