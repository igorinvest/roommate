package org.roommate.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test

/** The rules that keep a choice from sending traffic somewhere else than the user thinks. */
class ChoicesTest {
    private val catalog = listOf(Service("a", "A", true), Service("b", "B", false), Service("c", "C", false))
    private fun choices(config: Config = Config("p"), offers: Summary.Offers? = Summary.Offers(true, true), ways: List<Way> = Way.entries) =
        Choices(config, Summary("s", 443, ways.first(), ways, Routing.LISTED, Path.STREAMS, true, emptyList(), offers))

    @Test fun `the last service stays on`() {
        val c = choices(Config("p", catalog = catalog, services = listOf("b")))
        assertNull(c.withServices(setOf("b"), false))
        assertNull(c.withServices(setOf("a", "b", "c"), false))
        assertEquals(listOf("b", "c"), c.withServices(setOf("c"), true)?.services)
    }

    @Test fun `a service the server does not have is not chosen`() {
        val c = choices(Config("p", catalog = catalog, services = listOf("b", "gone")))
        assertEquals(setOf("b"), c.chosenServices)
        assertNull(c.withServices(setOf("b"), false))
        assertEquals(setOf("a"), choices(Config("p", catalog = catalog)).chosenServices)
    }

    @Test fun `the last app stays, or every app would go through the VPN`() {
        val c = choices(Config("p", routing = Routing.APPS, apps = setOf("x")))
        assertNull(c.withApp("x", false))
        assertNull(choices().withApp("x", false))
        assertEquals(Routing.APPS, choices().withApp("x", true)?.routing)
    }

    @Test fun `what the server does not carry is a problem`() {
        val some = choices(offers = Summary.Offers(streams = false, everything = false))
        assertNotNull(some.problem(Routing.FULL))
        assertNotNull(some.problem(Routing.APPS))
        assertNull(some.problem(Routing.LISTED))
        assertNotNull(choices().problem(Routing.LISTED))
        assertEquals(Path.TUNNEL, some.copy(config = Config("p", path = Path.STREAMS)).path)
    }

    @Test fun `a way in the server no longer has is not used`() {
        val c = choices(Config("p", way = Way.REALITY), ways = listOf(Way.WEBSOCKET))
        assertEquals(Way.WEBSOCKET, c.way)
        assertNull(c.otherWay)
        assertEquals(false, choices(Config("p", way = Way.REALITY)).offersQuic)
    }
}
