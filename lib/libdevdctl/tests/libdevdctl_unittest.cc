/*-
 * Copyright (c) 2016 Spectra Logic Corporation
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions, and the following disclaimer,
 *    without modification.
 * 2. Redistributions in binary form must reproduce at minimum a disclaimer
 *    substantially similar to the "NO WARRANTY" disclaimer below
 *    ("Disclaimer") and any redistribution must be conditioned upon
 *    including a substantially similar Disclaimer requirement for further
 *    binary redistribution.
 *
 * NO WARRANTY
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDERS OR CONTRIBUTORS BE LIABLE FOR SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGES.
 *
 * Authors: Alan Somers         (Spectra Logic Corporation)
 */

#include <gtest/gtest.h>

#include <list>
#include <map>
#include <string>

#include <devdctl/guid.h>
#include <devdctl/event.h>
#include <devdctl/event_factory.h>

using namespace DevdCtl;
using namespace std;
using namespace testing;

#define REGISTRY_SIZE 2

struct DevNameTestParams
{
	const char* evs;
	bool is_disk;
	const char* devname;
};

class DevNameTest : public TestWithParam<DevNameTestParams>{
protected:
	virtual void SetUp()
	{
		m_factory = new EventFactory();
		m_factory->UpdateRegistry(s_registry, REGISTRY_SIZE);
	}

	virtual void TearDown()
	{
		if (m_ev) delete m_ev;
		if (m_factory) delete m_factory;
	}

	EventFactory *m_factory;
	Event *m_ev;
	static EventFactory::Record s_registry[REGISTRY_SIZE];
};

DevdCtl::EventFactory::Record DevNameTest::s_registry[REGISTRY_SIZE] = {
	{ Event::NOTIFY, "DEVFS", &DevfsEvent::Builder },
	{ Event::NOTIFY, "GEOM", &GeomEvent::Builder }
};

TEST_P(DevNameTest, TestDevname) {
	std::string devname;
	DevNameTestParams param = GetParam();
	
	string evString(param.evs);
	m_ev = Event::CreateEvent(*m_factory, evString);
	m_ev->DevName(devname);
	EXPECT_STREQ(param.devname, devname.c_str());
}

TEST_P(DevNameTest, TestIsDiskDev) {
	DevNameTestParams param = GetParam();

	string evString(param.evs);
	m_ev = Event::CreateEvent(*m_factory, evString);
	EXPECT_EQ(param.is_disk, m_ev->IsDiskDev());
}

INSTANTIATE_TEST_SUITE_P(IsDiskDevTestInstantiation, DevNameTest, Values(
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=da6\n",
		.is_disk = true, .devname = "da6"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=cuau0\n",
		.is_disk = false, .devname = "cuau0"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=ada6\n",
		.is_disk = true, .devname = "ada6"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=da6p1\n",
		.is_disk = true, .devname = "da6p1"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=ada6p1\n",
		.is_disk = true, .devname = "ada6p1"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=da6s0p1\n",
		.is_disk = true, .devname = "da6s0p1"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=ada6s0p1\n",
		.is_disk = true, .devname = "ada6s0p1"},
	/* 
	 * Test physical path nodes.  These are currently all set to false since
	 * physical path nodes are implemented with symlinks, and most CAM and
	 * ZFS operations can't use symlinked device nodes
	 */
	/* A SpectraBSD-style physical path node*/
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=enc@50030480019f53fd/elmtype@array_device/slot@18/da\n",
		.is_disk = false, .devname = "enc@50030480019f53fd/elmtype@array_device/slot@18/da"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=enc@50030480019f53fd/elmtype@array_device/slot@18/pass\n",
		.is_disk = false, .devname = "enc@50030480019f53fd/elmtype@array_device/slot@18/pass"},
	/* A FreeBSD-style physical path node */
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=enc@n50030480019f53fd/type@0/slot@18/elmdesc@ArrayDevice18/da6\n",
		.is_disk = true, .devname = "enc@n50030480019f53fd/type@0/slot@18/elmdesc@ArrayDevice18/da6"},
	(DevNameTestParams){
		.evs = "!system=DEVFS subsystem=CDEV type=CREATE cdev=enc@n50030480019f53fd/type@0/slot@18/elmdesc@ArrayDevice18/pass6\n",
		.is_disk = false, .devname = "enc@n50030480019f53fd/type@0/slot@18/elmdesc@ArrayDevice18/pass6"},
	
	/*
	 * Test some GEOM events
	 */
	(DevNameTestParams){
		.evs = "!system=GEOM subsystem=disk type=GEOM::physpath devname=da5\n",
		.is_disk = true, .devname = "da5"})
);

/*
 * Events without a trailing newline must be parsed correctly.  devctl(4) will
 * always include the trailing newline, but other libdevdctl consumers might
 * supply event strings from other sources.
 */
TEST(EventParseTest, NoTrailingNewline) {
	EventFactory factory(&Event::Builder);
	string evString("!system=ZFS subsystem=ZFS "
			"type=ereport.fs.zfs.vdev.spare "
			"pool_name=mypool "
			"timestamp=123456789");
	Event *ev;

	ev = Event::CreateEvent(factory, evString);
	ASSERT_TRUE(ev != NULL);
	EXPECT_EQ(123456789, ev->GetTimestamp().tv_sec);
	delete ev;
}

/*
 * Event values may be quoted and contain spaces.  Some ZFS payloads, such as
 * vdev_spare_paths, are emitted that way.
 */
TEST(EventParseTest, QuotedValueWithSpaces) {
	EventFactory factory(&Event::Builder);
	string evString("!system=ZFS subsystem=ZFS "
			"type=ereport.fs.zfs.vdev.spare "
			"vdev_spare_paths=\"foo bar baz\" "
			"pool_name=mypool\n");
	Event *ev;

	ev = Event::CreateEvent(factory, evString);
	ASSERT_TRUE(ev != NULL);
	EXPECT_TRUE(ev->Contains("vdev_spare_paths"));
	EXPECT_EQ(string("foo bar baz"), ev->Value("vdev_spare_paths"));
	delete ev;
}

/*
 * A backslash-escaped backslash inside a quoted value is a literal quote.
 */
TEST(EventParseTest, QuotedValueWithEmbeddedBackslash) {
	EventFactory factory(&Event::Builder);
	string evString("!system=ZFS subsystem=ZFS "
			"type=ereport.fs.zfs.vdev.spare "
			"vdev_spare_paths=\"foo\\\\baz\" "
			"pool_name=mypool\n");
	Event *ev;

	ev = Event::CreateEvent(factory, evString);
	ASSERT_TRUE(ev != NULL);
	EXPECT_TRUE(ev->Contains("vdev_spare_paths"));
	EXPECT_EQ(string("foo\\baz"), ev->Value("vdev_spare_paths"));
	delete ev;
}

/*
 * A backslash-escaped quote inside a quoted value is a literal quote.
 */
TEST(EventParseTest, QuotedValueWithEmbeddedQuote) {
	EventFactory factory(&Event::Builder);
	string evString("!system=ZFS subsystem=ZFS "
			"type=ereport.fs.zfs.vdev.spare "
			"vdev_spare_paths=\"foo \\\"bar\\\" baz\" "
			"pool_name=mypool\n");
	Event *ev;

	ev = Event::CreateEvent(factory, evString);
	ASSERT_TRUE(ev != NULL);
	EXPECT_TRUE(ev->Contains("vdev_spare_paths"));
	EXPECT_EQ(string("foo \"bar\" baz"), ev->Value("vdev_spare_paths"));
	delete ev;
}
